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

#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT 0x4000
#endif

#ifndef VK_MEDIA_NEXT_TRACK
#define VK_MEDIA_NEXT_TRACK 0xB0
#define VK_MEDIA_PREV_TRACK 0xB1
#define VK_MEDIA_STOP       0xB2
#define VK_MEDIA_PLAY_PAUSE 0xB3
#endif

#ifndef APPCOMMAND_MEDIA_NEXTTRACK
#define APPCOMMAND_MEDIA_NEXTTRACK     11
#define APPCOMMAND_MEDIA_PREVIOUSTRACK 12
#define APPCOMMAND_MEDIA_STOP          13
#define APPCOMMAND_MEDIA_PLAY_PAUSE    14
#endif

#ifndef APPCOMMAND_MEDIA_PLAY
#define APPCOMMAND_MEDIA_PLAY          46
#define APPCOMMAND_MEDIA_PAUSE         47
#define APPCOMMAND_MEDIA_FAST_FORWARD  49
#define APPCOMMAND_MEDIA_REWIND        50
#endif

#define IT_HK_PLAY_PAUSE 0x5101
#define IT_HK_NEXT_TRACK 0x5102
#define IT_HK_PREV_TRACK 0x5103
#define IT_HK_STOP       0x5104

#define IT_MEDIA_PLAY_PAUSE   1
#define IT_MEDIA_PLAY         2
#define IT_MEDIA_PAUSE        3
#define IT_MEDIA_STOP         4
#define IT_MEDIA_NEXT         5
#define IT_MEDIA_PREV         6
#define IT_MEDIA_FAST_FORWARD 7
#define IT_MEDIA_REWIND       8

static HWND g_hwnd = NULL;
static WNDPROC g_orig_proc = NULL;
static volatile LONG g_is_ambient = 0;
static volatile LONG g_applied = 0;
static volatile LONG g_nav_back_pending = 0;
static volatile LONG g_nav_fwd_pending = 0;
static ULONGLONG g_last_nav_tick = 0;
static volatile LONG g_media_cmd_pending = 0;
static volatile LONG g_media_hotkeys_enabled = 1;
static volatile LONG g_media_hotkeys_registered = 0;
static ULONGLONG g_last_media_tick = 0;
static LONG g_last_media_cmd = 0;
static volatile LONG g_rclick_pending = 0;
static volatile LONG g_rclick_x_x10 = 0;
static volatile LONG g_rclick_y_x10 = 0;
static volatile LONG g_mouse_x_x10 = -10000;
static volatile LONG g_mouse_y_x10 = -10000;
static volatile LONG g_lbutton_down = 0;
static volatile LONG g_pointer_cursor = 0;
static volatile LONG g_lyrics_scroll_capture = 0;
static volatile LONG g_lyrics_wheel_delta = 0;
static volatile LONG g_track_gen = 1;
static volatile LONG g_exiting = 0;
static HANDLE g_hidden_child_proc = NULL;

// Middle-mouse auto-scroll state (click middle-mouse to toggle smooth fast scroll, or hold-drag!)
#define IT_AUTOSCROLL_TIMER_ID 0x4555
static bool g_autoscroll_active = false;
static bool g_autoscroll_dragged = false;
static int g_autoscroll_anchor_x = 0;
static int g_autoscroll_anchor_y = 0;
static int g_autoscroll_cur_x = 0;
static int g_autoscroll_cur_y = 0;
static bool g_in_synthetic_wheel = false;

static void stop_autoscroll(HWND hwnd) {
    if (g_autoscroll_active) {
        g_autoscroll_active = false;
        g_autoscroll_dragged = false;
        KillTimer(hwnd, IT_AUTOSCROLL_TIMER_ID);
        SetCursor(LoadCursorW(NULL, IDC_ARROW));
    }
}

static void enqueue_media_cmd(HWND hwnd, LONG cmd) {
    ULONGLONG now = GetTickCount64();
    if (cmd == g_last_media_cmd && (now - g_last_media_tick) < 85) {
        return;
    }
    g_last_media_cmd = cmd;
    g_last_media_tick = now;
    InterlockedExchange(&g_media_cmd_pending, cmd);
    if (hwnd && IsWindow(hwnd)) {
        InvalidateRect(hwnd, NULL, FALSE);
        PostMessageW(hwnd, WM_NULL, 0, 0);
    }
}

static void register_global_media_hotkeys(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    if (InterlockedCompareExchange(&g_media_hotkeys_registered, 0, 0) != 0) return;
    RegisterHotKey(hwnd, IT_HK_PLAY_PAUSE, MOD_NOREPEAT, VK_MEDIA_PLAY_PAUSE);
    RegisterHotKey(hwnd, IT_HK_NEXT_TRACK, MOD_NOREPEAT, VK_MEDIA_NEXT_TRACK);
    RegisterHotKey(hwnd, IT_HK_PREV_TRACK, MOD_NOREPEAT, VK_MEDIA_PREV_TRACK);
    RegisterHotKey(hwnd, IT_HK_STOP,       MOD_NOREPEAT, VK_MEDIA_STOP);
    InterlockedExchange(&g_media_hotkeys_registered, 1);
}

static void unregister_global_media_hotkeys(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    if (InterlockedExchange(&g_media_hotkeys_registered, 0) == 0) return;
    UnregisterHotKey(hwnd, IT_HK_PLAY_PAUSE);
    UnregisterHotKey(hwnd, IT_HK_NEXT_TRACK);
    UnregisterHotKey(hwnd, IT_HK_PREV_TRACK);
    UnregisterHotKey(hwnd, IT_HK_STOP);
}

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
                    // Ambient Now Playing header: right ~335pt has search/account/collapse/settings + min/max/close
                    if (lx < lw - 335.0f) {
                        return HTCAPTION;
                    }
                } else {
                    // Main top bar:
                    //   Left 0..92pt: Back/Forward buttons
                    //   Center search bar: width clamp(lw * 0.36, 260, 460)
                    //   Right ~370pt: Account + Queue + Settings + Min/Max/Close
                    float sw = lw * 0.36f;
                    if (sw < 260.0f) sw = 260.0f;
                    if (sw > 460.0f) sw = 460.0f;
                    float search_l = (lw - sw) * 0.5f - 10.0f;
                    float search_r = (lw + sw) * 0.5f + 10.0f;
                    float right_controls_l = lw - 370.0f;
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
            ULONGLONG now = GetTickCount64();
            if (xbtn == XBUTTON1) {
                if (now - g_last_nav_tick >= 120) {
                    g_last_nav_tick = now;
                    InterlockedExchange(&g_nav_back_pending, 1);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return TRUE;
            } else if (xbtn == XBUTTON2) {
                if (now - g_last_nav_tick >= 120) {
                    g_last_nav_tick = now;
                    InterlockedExchange(&g_nav_fwd_pending, 1);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return TRUE;
            }
            break;
        }

        case WM_XBUTTONUP: {
            // Consume XBUTTON up so DefWindowProcW does NOT synthesize a duplicate WM_APPCOMMAND!
            WORD xbtn = GET_XBUTTON_WPARAM(wParam);
            if (xbtn == XBUTTON1 || xbtn == XBUTTON2) {
                return TRUE;
            }
            break;
        }

        case WM_HOTKEY: {
            if (wParam == IT_HK_PLAY_PAUSE) {
                enqueue_media_cmd(hwnd, IT_MEDIA_PLAY_PAUSE);
                return 0;
            } else if (wParam == IT_HK_NEXT_TRACK) {
                enqueue_media_cmd(hwnd, IT_MEDIA_NEXT);
                return 0;
            } else if (wParam == IT_HK_PREV_TRACK) {
                enqueue_media_cmd(hwnd, IT_MEDIA_PREV);
                return 0;
            } else if (wParam == IT_HK_STOP) {
                enqueue_media_cmd(hwnd, IT_MEDIA_STOP);
                return 0;
            }
            break;
        }

        case WM_APPCOMMAND: {
            UINT cmd = GET_APPCOMMAND_LPARAM(lParam);
            // Media keys & headset/remote commands (Play/Pause, Play, Pause, Stop, Next, Prev, Fast-Forward, Rewind!)
            if (cmd == APPCOMMAND_MEDIA_PLAY_PAUSE) { enqueue_media_cmd(hwnd, IT_MEDIA_PLAY_PAUSE); return TRUE; }
            if (cmd == APPCOMMAND_MEDIA_PLAY)       { enqueue_media_cmd(hwnd, IT_MEDIA_PLAY);       return TRUE; }
            if (cmd == APPCOMMAND_MEDIA_PAUSE)      { enqueue_media_cmd(hwnd, IT_MEDIA_PAUSE);      return TRUE; }
            if (cmd == APPCOMMAND_MEDIA_STOP)       { enqueue_media_cmd(hwnd, IT_MEDIA_STOP);       return TRUE; }
            if (cmd == APPCOMMAND_MEDIA_NEXTTRACK)  { enqueue_media_cmd(hwnd, IT_MEDIA_NEXT);       return TRUE; }
            if (cmd == APPCOMMAND_MEDIA_PREVIOUSTRACK) { enqueue_media_cmd(hwnd, IT_MEDIA_PREV);    return TRUE; }
            if (cmd == APPCOMMAND_MEDIA_FAST_FORWARD)  { enqueue_media_cmd(hwnd, IT_MEDIA_FAST_FORWARD); return TRUE; }
            if (cmd == APPCOMMAND_MEDIA_REWIND)        { enqueue_media_cmd(hwnd, IT_MEDIA_REWIND);       return TRUE; }

            // Only handle non-mouse browser back/forward keys (mouse XBUTTONs are handled above without double-firing)
            if (GET_DEVICE_LPARAM(lParam) == FAPPCOMMAND_MOUSE) {
                if (cmd == APPCOMMAND_BROWSER_BACKWARD || cmd == APPCOMMAND_BROWSER_FORWARD) {
                    return TRUE;
                }
                break;
            }
            ULONGLONG now = GetTickCount64();
            if (cmd == APPCOMMAND_BROWSER_BACKWARD) {
                if (now - g_last_nav_tick >= 120) {
                    g_last_nav_tick = now;
                    InterlockedExchange(&g_nav_back_pending, 1);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return TRUE;
            } else if (cmd == APPCOMMAND_BROWSER_FORWARD) {
                if (now - g_last_nav_tick >= 120) {
                    g_last_nav_tick = now;
                    InterlockedExchange(&g_nav_fwd_pending, 1);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return TRUE;
            }
            break;
        }

        case WM_MOUSEMOVE: {
            float scale = get_dpi_scale(hwnd);
            if (scale <= 0.1f) scale = 1.0f;
            int px = GET_X_LPARAM(lParam);
            int py = GET_Y_LPARAM(lParam);
            InterlockedExchange(&g_mouse_x_x10, (LONG)((float)px / scale * 10.0f));
            InterlockedExchange(&g_mouse_y_x10, (LONG)((float)py / scale * 10.0f));
            if (g_autoscroll_active) {
                g_autoscroll_cur_x = px;
                g_autoscroll_cur_y = py;
                int dy = py - g_autoscroll_anchor_y;
                if (dy > 14 || dy < -14) g_autoscroll_dragged = true;
            }
            break;
        }

        case WM_LBUTTONDOWN: {
            if (g_autoscroll_active) {
                stop_autoscroll(hwnd);
                return 0;
            }
            float scale = get_dpi_scale(hwnd);
            if (scale <= 0.1f) scale = 1.0f;
            InterlockedExchange(&g_mouse_x_x10, (LONG)((float)GET_X_LPARAM(lParam) / scale * 10.0f));
            InterlockedExchange(&g_mouse_y_x10, (LONG)((float)GET_Y_LPARAM(lParam) / scale * 10.0f));
            InterlockedExchange(&g_lbutton_down, 1);
            break;
        }

        case WM_LBUTTONUP: {
            InterlockedExchange(&g_lbutton_down, 0);
            break;
        }

        case WM_MBUTTONDOWN: {
            if (g_autoscroll_active) {
                stop_autoscroll(hwnd);
            } else {
                g_autoscroll_active = true;
                g_autoscroll_dragged = false;
                g_autoscroll_anchor_x = GET_X_LPARAM(lParam);
                g_autoscroll_anchor_y = GET_Y_LPARAM(lParam);
                g_autoscroll_cur_x = g_autoscroll_anchor_x;
                g_autoscroll_cur_y = g_autoscroll_anchor_y;
                SetTimer(hwnd, IT_AUTOSCROLL_TIMER_ID, 16, NULL);
                SetCursor(LoadCursorW(NULL, IDC_SIZENS));
            }
            return 0;
        }

        case WM_MBUTTONUP: {
            // If the user held middle mouse and dragged away from anchor, release stops scrolling cleanly
            if (g_autoscroll_active && g_autoscroll_dragged) {
                stop_autoscroll(hwnd);
            }
            return 0;
        }

        case WM_TIMER: {
            if (wParam == IT_AUTOSCROLL_TIMER_ID && g_autoscroll_active) {
                int dy = g_autoscroll_cur_y - g_autoscroll_anchor_y;
                int abs_dy = dy < 0 ? -dy : dy;
                if (abs_dy > 12) {
                    // Non-linear smooth velocity curve: gentle near anchor, blazing fast further away!
                    double norm = (double)(abs_dy - 12);
                    double mag = norm * 2.4 + (norm * norm) * 0.015;
                    if (mag > 2200.0) mag = 2200.0;
                    int delta = (int)(dy > 0 ? -mag : mag);
                    POINT pt = { g_autoscroll_anchor_x, g_autoscroll_anchor_y };
                    ClientToScreen(hwnd, &pt);
                    WPARAM wp = MAKEWPARAM(0, (SHORT)delta);
                    LPARAM lp = MAKELPARAM(pt.x, pt.y);
                    g_in_synthetic_wheel = true;
                    if (g_orig_proc) {
                        CallWindowProcW(g_orig_proc, hwnd, WM_MOUSEWHEEL, wp, lp);
                    }
                    g_in_synthetic_wheel = false;
                }
                return 0;
            }
            break;
        }

        case WM_MOUSEWHEEL: {
            short raw_delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (InterlockedCompareExchange(&g_lyrics_scroll_capture, 0, 0) != 0) {
                InterlockedExchangeAdd(&g_lyrics_wheel_delta, (LONG)raw_delta);
                InvalidateRect(hwnd, NULL, FALSE);
                PostMessageW(hwnd, WM_NULL, 0, 0);
                return 0;
            }
            if (!g_in_synthetic_wheel && g_orig_proc) {
                // Boost sluggish default wheel scroll by 2.6x so browsing playlists & Home feels effortless!
                int boosted = (int)((float)raw_delta * 2.6f);
                if (boosted > 12000) boosted = 12000;
                if (boosted < -12000) boosted = -12000;
                WPARAM new_wp = MAKEWPARAM(GET_KEYSTATE_WPARAM(wParam), (SHORT)boosted);
                return CallWindowProcW(g_orig_proc, hwnd, msg, new_wp, lParam);
            }
            break;
        }

        case WM_SETCURSOR: {
            if (LOWORD(lParam) == HTCLIENT) {
                if (g_autoscroll_active) {
                    SetCursor(LoadCursorW(NULL, IDC_SIZENS));
                    return TRUE;
                }
                if (InterlockedCompareExchange(&g_pointer_cursor, 0, 0) != 0) {
                    SetCursor(LoadCursorW(NULL, IDC_HAND));
                    return TRUE;
                }
                SetCursor(LoadCursorW(NULL, IDC_ARROW));
                return TRUE;
            }
            break;
        }

        case WM_KEYDOWN: {
            if (wParam == VK_ESCAPE && g_autoscroll_active) {
                stop_autoscroll(hwnd);
                return 0;
            }
            // Fallback for hardware media keys when focused (in case another app claimed RegisterHotKey)
            if (wParam == VK_MEDIA_PLAY_PAUSE) { enqueue_media_cmd(hwnd, IT_MEDIA_PLAY_PAUSE); return 0; }
            if (wParam == VK_MEDIA_NEXT_TRACK) { enqueue_media_cmd(hwnd, IT_MEDIA_NEXT);       return 0; }
            if (wParam == VK_MEDIA_PREV_TRACK) { enqueue_media_cmd(hwnd, IT_MEDIA_PREV);       return 0; }
            if (wParam == VK_MEDIA_STOP)       { enqueue_media_cmd(hwnd, IT_MEDIA_STOP);       return 0; }
            break;
        }

        case WM_CLOSE: {
            InterlockedExchange(&g_exiting, 1);
            unregister_global_media_hotkeys(hwnd);
            ShowWindow(hwnd, SW_HIDE);
            break;
        }

        case WM_DESTROY: {
            unregister_global_media_hotkeys(hwnd);
            break;
        }

        case WM_KILLFOCUS: {
            stop_autoscroll(hwnd);
            InterlockedExchange(&g_lbutton_down, 0);
            break;
        }

        case WM_RBUTTONDOWN: {
            if (g_autoscroll_active) {
                stop_autoscroll(hwnd);
                return 0;
            }
            // Forward mouse position & wake UI loop on right-down so hovered_song is 100% fresh before WM_RBUTTONUP!
            float scale = get_dpi_scale(hwnd);
            if (scale <= 0.1f) scale = 1.0f;
            float lx = (float)GET_X_LPARAM(lParam) / scale;
            float ly = (float)GET_Y_LPARAM(lParam) / scale;
            InterlockedExchange(&g_mouse_x_x10, (LONG)(lx * 10.0f));
            InterlockedExchange(&g_mouse_y_x10, (LONG)(ly * 10.0f));
            if (g_orig_proc) {
                CallWindowProcW(g_orig_proc, hwnd, WM_MOUSEMOVE, 0, lParam);
            }
            InvalidateRect(hwnd, NULL, FALSE);
            PostMessageW(hwnd, WM_NULL, 0, 0);
            return 0;
        }

        case WM_RBUTTONUP: {
            if (g_autoscroll_active) {
                stop_autoscroll(hwnd);
                return 0;
            }
            float scale = get_dpi_scale(hwnd);
            if (scale <= 0.1f) scale = 1.0f;
            float lx = (float)GET_X_LPARAM(lParam) / scale;
            float ly = (float)GET_Y_LPARAM(lParam) / scale;
            InterlockedExchange(&g_mouse_x_x10, (LONG)(lx * 10.0f));
            InterlockedExchange(&g_mouse_y_x10, (LONG)(ly * 10.0f));
            InterlockedExchange(&g_rclick_x_x10, (LONG)(lx * 10.0f));
            InterlockedExchange(&g_rclick_y_x10, (LONG)(ly * 10.0f));
            InterlockedExchange(&g_rclick_pending, 1);
            // Immediately wake the Blood event loop so right-click opens on millisecond 0!
            InvalidateRect(hwnd, NULL, FALSE);
            PostMessageW(hwnd, WM_NULL, 0, 0);
            return 0;
        }

        case WM_CONTEXTMENU: {
            // Suppress default Windows system menu on client area so our custom Maple menu handles it cleanly
            return 0;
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

    if (InterlockedCompareExchange(&g_media_hotkeys_enabled, 0, 0) != 0) {
        register_global_media_hotkeys(found);
    }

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
    InterlockedExchange(&g_exiting, 1);
    if (g_hwnd && IsWindow(g_hwnd)) {
        unregister_global_media_hotkeys(g_hwnd);
        ShowWindow(g_hwnd, SW_HIDE);
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
    }
}

void it_win_hide_for_exit(void) {
    InterlockedExchange(&g_exiting, 1);
    if (g_hwnd && IsWindow(g_hwnd)) {
        unregister_global_media_hotkeys(g_hwnd);
        ShowWindow(g_hwnd, SW_HIDE);
    }
    HANDLE cp = (HANDLE)InterlockedExchangePointer((PVOID *)&g_hidden_child_proc, NULL);
    if (cp) {
        TerminateProcess(cp, 0);
    }
}

void it_win_exit_now(int32_t code) {
    ExitProcess((UINT)code);
}

void it_win_set_media_hotkeys(int32_t enabled) {
    LONG next = enabled ? 1 : 0;
    InterlockedExchange(&g_media_hotkeys_enabled, next);
    if (g_hwnd && IsWindow(g_hwnd)) {
        if (next) {
            register_global_media_hotkeys(g_hwnd);
        } else {
            unregister_global_media_hotkeys(g_hwnd);
        }
    }
}

int32_t it_win_poll_media_cmd(void) {
    return (int32_t)InterlockedExchange(&g_media_cmd_pending, 0);
}

int32_t it_win_poll_nav(void) {
    if (InterlockedExchange(&g_nav_back_pending, 0) != 0) {
        return -1;
    }
    if (InterlockedExchange(&g_nav_fwd_pending, 0) != 0) {
        return 1;
    }
    return 0;
}

int32_t it_win_take_rclick(void) {
    return InterlockedExchange(&g_rclick_pending, 0) != 0 ? 1 : 0;
}

float it_win_rclick_x(void) {
    return (float)InterlockedCompareExchange(&g_rclick_x_x10, 0, 0) / 10.0f;
}

float it_win_rclick_y(void) {
    return (float)InterlockedCompareExchange(&g_rclick_y_x10, 0, 0) / 10.0f;
}

float it_win_mouse_x(void) {
    return (float)InterlockedCompareExchange(&g_mouse_x_x10, -10000, -10000) / 10.0f;
}

float it_win_mouse_y(void) {
    return (float)InterlockedCompareExchange(&g_mouse_y_x10, -10000, -10000) / 10.0f;
}

int32_t it_win_mouse_down(void) {
    return InterlockedCompareExchange(&g_lbutton_down, 0, 0) != 0 ? 1 : 0;
}

void it_win_set_pointer_cursor(int32_t hand) {
    LONG prev = InterlockedExchange(&g_pointer_cursor, hand ? 1 : 0);
    if (prev != (hand ? 1 : 0) && g_hwnd && IsWindow(g_hwnd) && !g_autoscroll_active) {
        SetCursor(LoadCursorW(NULL, hand ? IDC_HAND : IDC_ARROW));
    }
}

int32_t it_win_copy_text(const char *ptr, size_t len) {
    if (!ptr || len == 0) return 0;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, ptr, (int)len, NULL, 0);
    if (wlen <= 0) return 0;
    HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, (size_t)(wlen + 1) * sizeof(wchar_t));
    if (!hmem) return 0;
    wchar_t *wbuf = (wchar_t *)GlobalLock(hmem);
    if (!wbuf) {
        GlobalFree(hmem);
        return 0;
    }
    MultiByteToWideChar(CP_UTF8, 0, ptr, (int)len, wbuf, wlen);
    wbuf[wlen] = 0;
    GlobalUnlock(hmem);
    if (!OpenClipboard(g_hwnd)) {
        GlobalFree(hmem);
        return 0;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, hmem)) {
        CloseClipboard();
        GlobalFree(hmem);
        return 0;
    }
    CloseClipboard();
    return 1;
}

void it_win_trim_memory(void) {
    // Safely trims cold startup/shader/decoder pages out of physical RAM (equivalent to EmptyWorkingSet)
    SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0);
}

int32_t it_win_run_hidden(const char *cmd_ptr, size_t cmd_len, int32_t timeout_ms) {
    if (!cmd_ptr || cmd_len == 0) return -1;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, cmd_ptr, (int)cmd_len, NULL, 0);
    if (wlen <= 0 || wlen > 4090) return -2;
    wchar_t wcmd[4096];
    MultiByteToWideChar(CP_UTF8, 0, cmd_ptr, (int)cmd_len, wcmd, 4095);
    wcmd[wlen] = 0;

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    if (InterlockedCompareExchange(&g_exiting, 0, 0) != 0) return -4;
    if (!CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        return -3;
    }
    InterlockedExchangePointer((PVOID *)&g_hidden_child_proc, pi.hProcess);
    DWORD wait_ms = timeout_ms > 0 ? (DWORD)timeout_ms : 20000;
    DWORD wr = WaitForSingleObject(pi.hProcess, wait_ms);
    InterlockedExchangePointer((PVOID *)&g_hidden_child_proc, NULL);
    DWORD exit_code = 1;
    if (wr == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &exit_code);
    } else {
        TerminateProcess(pi.hProcess, 1);
        exit_code = 124;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int32_t)exit_code;
}

void it_win_set_lyrics_scroll_capture(int32_t active) {
    InterlockedExchange(&g_lyrics_scroll_capture, active ? 1 : 0);
    if (!active) {
        InterlockedExchange(&g_lyrics_wheel_delta, 0);
    }
}

int32_t it_win_take_lyrics_wheel(void) {
    return (int32_t)InterlockedExchange(&g_lyrics_wheel_delta, 0);
}

int32_t it_win_bump_track_gen(void) {
    return (int32_t)InterlockedIncrement(&g_track_gen);
}

int32_t it_win_track_gen(void) {
    return (int32_t)InterlockedCompareExchange(&g_track_gen, 0, 0);
}
