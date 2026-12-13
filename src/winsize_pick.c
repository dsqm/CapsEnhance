/* ================= 窗口大小记忆：抓取一个窗口的当前比例（共享） =================
   见 winsize_pick.h 顶部的分层理由。本文件只碰窗口 / 显示器 / 进程查询与
   RECT，不包含 cap.h，也不弹任何提示 —— 主程序与设置程序共用这一份，
   两边的"什么算可用窗口、视觉边界怎么量、工作区取哪个"因此不会漂。

   ★ 这里刻意**不**做最大化 / 最小化的"按还原态尺寸"处理：那是保存动作的
     业务（要 GetWindowPlacement().rcNormalPosition + 当前 delta 反推），
     留在 winsize.c 的 DoSave 里。本模块只回答"这个窗口现在长什么样"。 */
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

/* 视觉边界：优先 DWM 的扩展边框，失败回退窗口矩形。 */
static BOOL VisualRect(HWND h, RECT* out) {
    if (!h || !out) return FALSE;
    RECT r;
    if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS,
                                        &r, sizeof(r)))) {
        *out = r;
        return TRUE;
    }
    return GetWindowRect(h, out) != FALSE;
}

/* 窗口所在显示器的工作区（rcWork，已排除任务栏）。 */
static BOOL WorkRect(HWND h, RECT* out) {
    HMONITOR mon = MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST);
    if (!mon) return FALSE;
    MONITORINFO mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return FALSE;
    *out = mi.rcWork;
    return TRUE;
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

BOOL WinSizePickCapture(HWND h, int ratio[4], RECT* visual, RECT* work) {
    if (!h) return FALSE;
    RECT v = { 0, 0, 0, 0 }, w = { 0, 0, 0, 0 };
    const BOOL needV = (visual != NULL) || (ratio != NULL);
    const BOOL needW = (work != NULL) || (ratio != NULL);
    if (needV && !VisualRect(h, &v)) return FALSE;
    if (needW && !WorkRect(h, &w)) return FALSE;
    if (visual) *visual = v;
    if (work)   *work = w;
    if (ratio)  WinSizeRatioFromRect(&v, &w, ratio);
    return TRUE;
}
