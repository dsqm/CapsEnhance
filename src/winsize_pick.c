/* ================= 窗口大小记忆：抓取一个窗口的当前状态（共享） =================
   见 winsize_pick.h 顶部的分层理由。本文件只碰窗口 / 显示器 / 进程查询与
   RECT，不包含 cap.h，也不弹任何提示 —— 主程序与设置程序共用这一份，
   两边的"什么算可用窗口、视觉边界怎么量、工作区取哪个、最大化按还原态尺寸"
   因此不会漂。

   ★ 最大化 / 最小化的"按还原态尺寸"处理在这里：用
     `GetWindowPlacement().rcNormalPosition` 当窗口矩形，再配合当前实测的
     `delta = 视觉 - 窗口` 反推视觉矩形。主程序保存与设置页抓取因此同一口径。
   抓取结果填完整一条 entry：name / left / top / wDip / hDip，以及保存时的
   现场快照（物理像素、DPI、最大化、类名、显示器、工作区）。是否按还原态抓的
   通过 `fromNormal` 告诉调用方（提示文案要用），不进存储。**不采窗口标题**。 */
#include "winsize_pick.h"
#include "winsize_store.h"

#include <dwmapi.h>
#include <string.h>
#include <wchar.h>

#pragma comment(lib, "dwmapi.lib")

/* 桌面壳与任务栏也是"光标下的顶层窗口"的候选，但给它们存/还原大小毫无意义。
   类名清单与主程序的 WinIsShellClass（winmove.c）一致 —— 后者住在主程序里、
   设置页链不到，而本模块按约定不 include cap.h，所以只能在这里保留同一组
   类名。两处要一起改。 */
static BOOL IsShellWindow(HWND h) {
    WCHAR cls[64] = L"";
    if (!GetClassNameW(h, cls, 64)) return FALSE;
    return wcscmp(cls, L"Shell_TrayWnd") == 0
        || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0
        || wcscmp(cls, L"Progman") == 0
        || wcscmp(cls, L"WorkerW") == 0;
}

BOOL WinSizePickVisual(HWND h, RECT* out) {
    if (!h || !out) return FALSE;
    RECT r;
    if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS,
                                        &r, sizeof(r)))) {
        *out = r;
        return TRUE;
    }
    return GetWindowRect(h, out) != FALSE;
}

static BOOL PickMonitorInfo(HWND h, MONITORINFOEXW* mi) {
    if (!h || !mi) return FALSE;
    HMONITOR mon = MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST);
    if (!mon) return FALSE;
    memset(mi, 0, sizeof(*mi));
    mi->cbSize = sizeof(*mi);
    return GetMonitorInfoW(mon, (MONITORINFO*)mi) != FALSE;
}

BOOL WinSizePickWork(HWND h, RECT* out) {
    if (!h || !out) return FALSE;
    MONITORINFOEXW mi;
    if (!PickMonitorInfo(h, &mi)) return FALSE;
    *out = mi.rcWork;
    return TRUE;
}

int WinSizePickDpi(HWND h) {
    UINT d = 0;
    if (h) d = GetDpiForWindow(h);
    if (d == 0) {
        HDC dc = GetDC(NULL);
        if (dc) {
            d = (UINT)GetDeviceCaps(dc, LOGPIXELSY);
            ReleaseDC(NULL, dc);
        }
    }
    return d ? (int)d : 96;
}

BOOL WinSizePickTarget(POINT pt, HWND* out) {
    if (!out) return FALSE;
    *out = NULL;
    HWND hit = WindowFromPoint(pt);
    if (!hit) return FALSE;
    HWND top = GetAncestor(hit, GA_ROOT);
    if (!top || !IsWindow(top)) return FALSE;
    if (!IsWindowVisible(top)) return FALSE;
    if (IsIconic(top)) return FALSE;

    DWORD pid = 0;
    GetWindowThreadProcessId(top, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) return FALSE;
    if (IsShellWindow(top)) return FALSE;
    *out = top;
    return TRUE;
}

BOOL WinSizePickExe(HWND h, WCHAR* out, int cap) {
    if (!out || cap <= 0) return FALSE;
    out[0] = 0;
    if (!h) return FALSE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid) return FALSE;

    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return FALSE;
    WCHAR path[MAX_PATH];
    DWORD n = MAX_PATH;
    BOOL ok = QueryFullProcessImageNameW(p, 0, path, &n);
    CloseHandle(p);
    if (!ok || n == 0) return FALSE;

    WCHAR* base = path;
    for (WCHAR* s = path; *s; s++)
        if (*s == L'\\') base = s + 1;
    if (!*base) return FALSE;
    wcsncpy_s(out, (size_t)cap, base, _TRUNCATE);
    return out[0] != 0;
}

BOOL WinSizePickCapture(HWND h, WinSizeEntry* out, BOOL* fromNormal) {
    if (!h || !out) return FALSE;
    if (fromNormal) *fromNormal = FALSE;
    memset(out, 0, sizeof(*out));

    RECT wr;
    if (!GetWindowRect(h, &wr)) return FALSE;
    RECT cur;
    if (!WinSizePickVisual(h, &cur)) return FALSE;

    const BOOL wasMax = IsZoomed(h) != FALSE;
    const BOOL wasMin = IsIconic(h) != FALSE;

    RECT vis = cur;
    if (wasMax || wasMin) {
        /* 最大化/最小化：GetWindowRect 不是还原尺寸，用 rcNormalPosition
           作为窗口矩形，再把当前实测的 delta 加回去反推视觉矩形。 */
        RECT win = wr;
        WINDOWPLACEMENT wp;
        memset(&wp, 0, sizeof(wp));
        wp.length = sizeof(wp);
        if (GetWindowPlacement(h, &wp)) win = wp.rcNormalPosition;

        vis.left   = win.left   + (cur.left   - wr.left);
        vis.top    = win.top    + (cur.top    - wr.top);
        vis.right  = win.right  + (cur.right  - wr.right);
        vis.bottom = win.bottom + (cur.bottom - wr.bottom);
    }

    RECT work;
    MONITORINFOEXW mi;
    if (!PickMonitorInfo(h, &mi)) return FALSE;
    work = mi.rcWork;
    const int dpi = WinSizePickDpi(h);

    if (!WinSizePickExe(h, out->name, WINSIZE_NAME_MAX)) return FALSE;

    WinSizeFromRect(&vis, &work, dpi,
                    &out->left, &out->top, &out->wDip, &out->hDip);

    /* 现场快照：DPI、最大化、类名、工作区。只用于记录，目前不参与还原；
       类名拿不到就留空串。物理像素、显示器设备名不存 —— 前者能由
       DIP×DPI/96 算出来，后者对还原没有意义。 */
    out->dpi = dpi;
    out->maximized = wasMax ? 1 : 0;
    GetClassNameW(h, out->cls, WINSIZE_CLASS_MAX);   /* 失败保持空串 */
    out->work = work;

    if (fromNormal) *fromNormal = (wasMax || wasMin);
    /* savedAt 不由本函数填：调用方（Put / 设置页）自己决定保存时间。 */
    return TRUE;
}
