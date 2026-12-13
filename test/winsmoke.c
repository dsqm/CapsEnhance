/* 窗口大小记忆的端到端冒烟：真的拉起一个"别人进程"的窗口，把光标移上去，
   直接调 WinSizeRun（与执行线程里跑的是同一个函数）走完保存 -> 改窗口 -> 还原，
   再覆盖「该窗口未设置」「没找到窗口」两条提示，最后比对视觉矩形。

   为什么这样测：热键路径（钩子 -> PostAct -> 执行线程）已由 test_chord 用桩钉住；
   这里要验的是"真实窗口 + 真实 DWM 边界 + 真实 SetWindowPos"这一段 ——
   尤其是视觉边界与窗口边界的 delta 换算，单测（纯 RECT）覆盖不到。

   产物全部落在本目录（obj/smoke），不碰 bin 下的真配置。 */

#include "../src/cap.h"
#include "winsize.h"
#include "winsize_store.h"
#include "winsize_pick.h"

#include <dwmapi.h>
#include <fcntl.h>
#include <io.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "test_sandbox.h"   /* 左上角横幅 + 槽位 + Esc 中止（本探针会弹窗、动光标） */

#pragma comment(lib, "dwmapi.lib")

/* ---------- 主程序侧被引用到的几个符号：这里给桩 ---------- */
std::atomic<bool> g_recording{false};
void CapLog(const char*, ...) {}

/* 探针不链接 config.c：还原位置开关按默认值（打开）固定，与出厂配置一致。 */
int CfgBool(int id) { (void)id; return 1; }

static WCHAR g_lastTitle[128] = L"";
static WCHAR g_lastBody[512] = L"";
static BOOL  g_lastFail = FALSE;
static int   g_toasts = 0;

void ToastHideNow(void) { }
void ToastShow(BOOL fail, const WCHAR* title, const WCHAR* meta, const WCHAR* body) {
    g_lastFail = fail;
    g_toasts++;
    g_lastTitle[0] = 0;
    g_lastBody[0] = 0;
    if (title) wcsncpy_s(g_lastTitle, 128, title, _TRUNCATE);
    if (meta)  { wcscat_s(g_lastTitle, 128, L"["); wcscat_s(g_lastTitle, 128, meta); wcscat_s(g_lastTitle, 128, L"]"); }
    if (body)  wcsncpy_s(g_lastBody, 512, body, _TRUNCATE);
    wprintf(L"    (提示) fail=%d title=%ls body=%ls\n", fail, g_lastTitle, g_lastBody);
}

/* ---------- 小工具 ---------- */
static int g_fails = 0;
static void Check(BOOL ok, const wchar_t* name) {
    wprintf(L"  %ls  %ls\n", ok ? L"[OK]  " : L"[FAIL]", name);
    if (!ok) g_fails++;
}

static BOOL VisualRect(HWND h, RECT* out) {
    if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, out, sizeof(*out))))
        return TRUE;
    return GetWindowRect(h, out) != FALSE;
}

static BOOL ReadHwndFile(const WCHAR* path, HWND* out) {
    FILE* f = NULL;
    if (_wfopen_s(&f, path, L"r") != 0 || !f) return FALSE;
    unsigned long long v = 0;
    int got = fwscanf_s(f, L"%llx", &v);
    fclose(f);
    if (got != 1 || v == 0) return FALSE;
    *out = (HWND)(ULONG_PTR)v;
    return TRUE;
}

static BOOL FileExists(const WCHAR* path) {
    FILE* f = NULL;
    if (_wfopen_s(&f, path, L"r") != 0 || !f) return FALSE;
    fclose(f);
    return TRUE;
}

/* 必须和主程序同一个坐标空间（Per-Monitor V2 物理像素）：不然 SetCursorPos /
   GetWindowRect 全被系统虚拟化，WindowFromPoint 指到的就是另一个窗口 ——
   这正是本项目「坐标空间必须=物理像素」那条进程级前提。 */
static void DpiAware(void) {
    HMODULE u = GetModuleHandleW(L"user32.dll");
    if (!u) return;
    typedef BOOL(WINAPI* FnCtx)(HANDLE);
    FnCtx f = (FnCtx)GetProcAddress(u, "SetProcessDpiAwarenessContext");
    if (f && f((HANDLE)-4)) return;      /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */
    SetProcessDPIAware();
}

int wmain(void) {
    DpiAware();
    setlocale(LC_ALL, "");

    /* 沙盒：左上角横幅 + 槽位 + Esc 中止；收尾还原光标与前台窗口。 */
    if (!TstSandboxOpen(L"窗口大小（真实两进程）")) {
        wprintf(L"  [SKIP] 沙盒横幅建不出来（需交互桌面）\n");
        return 0;
    }
    _setmode(_fileno(stdout), _O_U8TEXT);

    WCHAR dir[MAX_PATH] = L"";
    GetModuleFileNameW(NULL, dir, MAX_PATH);
    WCHAR* slash = wcsrchr(dir, L'\\');
    if (slash) *slash = 0;

    WCHAR targetExe[MAX_PATH], hwndFile[MAX_PATH], quitFile[MAX_PATH];
    _snwprintf_s(targetExe, MAX_PATH, _TRUNCATE, L"%s\\winsmoke_target.exe", dir);
    _snwprintf_s(hwndFile, MAX_PATH, _TRUNCATE, L"%s\\target_hwnd.txt", dir);
    _snwprintf_s(quitFile, MAX_PATH, _TRUNCATE, L"%s\\target_quit.txt", dir);
    DeleteFileW(hwndFile);
    DeleteFileW(quitFile);

    /* 目标窗口：左上角槽位 1（横幅占 0），小窗即可 —— 位置/尺寸不进入断言 */
    RECT tr;
    TstCornerRect(640, 420, 1, &tr);
    int tw = (int)(tr.right - tr.left);
    int th = (int)(tr.bottom - tr.top);
    int tx = (int)tr.left;
    int ty = (int)tr.top;

    WCHAR cmd[MAX_PATH * 2];
    _snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"\"%s\" \"%s\" \"%s\" %d %d %d %d",
                 targetExe, hwndFile, quitFile, tx, ty, tw, th);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
        wprintf(L"拉不起目标进程 err=%lu\n", GetLastError());
        TstSandboxClose();
        return 2;
    }
    CloseHandle(pi.hThread);

    HWND target = NULL;
    for (int i = 0; i < 100 && !target; i++) {
        if (ReadHwndFile(hwndFile, &target)) break;
        Sleep(50);
    }
    if (!target) {
        wprintf(L"目标窗口没出现\n");
        TerminateProcess(pi.hProcess, 0);
        TstSandboxClose();
        return 2;
    }
    /* 目标窗与开发者正在用的程序可能叠在左上角：先把它带到前台，
       否则 WindowFromPoint 会命中上面那层窗口（探针验的就不是目标了）。 */
    TstBringFront(target);
    Sleep(300);

    POINT oldCur;
    GetCursorPos(&oldCur);

    RECT wantVis = { 0, 0, 0, 0 }, wantWork = { 0, 0, 0, 0 };
    WinSizeEntry cap;
    BOOL capFromNormal = FALSE;
    memset(&cap, 0, sizeof(cap));
    Check(WinSizePickCapture(target, &cap, &capFromNormal),
          L"抓取目标窗口：视觉矩形 + 工作区 + DPI + DIP 尺寸");
    Check(WinSizePickVisual(target, &wantVis) && WinSizePickWork(target, &wantWork),
          L"再取一次视觉矩形与工作区（对照用）");
    wprintf(L"    目标视觉矩形 [%ld,%ld..%ld,%ld] 工作区 [%ld,%ld..%ld,%ld] DIP %d×%d 还原态=%d\n",
            (long)wantVis.left, (long)wantVis.top, (long)wantVis.right, (long)wantVis.bottom,
            (long)wantWork.left, (long)wantWork.top, (long)wantWork.right, (long)wantWork.bottom,
            cap.wDip, cap.hDip, (int)capFromNormal);

    /* 光标移到目标窗口中心（WindowFromPoint 要命中它） */
    POINT pt = { (wantVis.left + wantVis.right) / 2, (wantVis.top + wantVis.bottom) / 2 };
    SetCursorPos(pt.x, pt.y);
    Sleep(300);

    /* ① 保存 */
    g_toasts = 0;
    WinSizeRun(pt, TRUE);
    Check(g_toasts == 1 && wcsstr(g_lastTitle, L"已保存窗口大小") != NULL && wcsstr(g_lastTitle, L"winsmoke_target.exe") != NULL,
          L"保存：提示「已保存窗口大小」且带目标 exe 名");
    Check(FileExists(WinSizeStorePath()), L"保存：WindowSizes.ini 已生成");

    TstCheckAbort();

    /* ② 把窗口改成完全不同的位置/大小，再还原 */
    SetWindowPos(target, NULL, tx + 200, ty + 120, 500, 380,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    Sleep(300);
    RECT changed;
    VisualRect(target, &changed);
    Check(!EqualRect(&changed, &wantVis), L"改动后窗口确实变了（对照组有效）");

    pt.x = (changed.left + changed.right) / 2;
    pt.y = (changed.top + changed.bottom) / 2;
    SetCursorPos(pt.x, pt.y);
    Sleep(200);
    g_toasts = 0;
    WinSizeRun(pt, FALSE);
    Check(g_toasts == 1 && g_lastTitle[0] == L'已' && wcsstr(g_lastTitle, L"已还原窗口大小") != NULL,
          L"还原：提示「已还原窗口大小」");
    Sleep(200);

    RECT got;
    VisualRect(target, &got);
    int tol = 3;
    wprintf(L"    还原后视觉矩形 [%ld,%ld..%ld,%ld]\n",
            (long)got.left, (long)got.top, (long)got.right, (long)got.bottom);
    Check(abs((int)(got.left - wantVis.left)) <= tol &&
          abs((int)(got.top - wantVis.top)) <= tol &&
          abs((int)(got.right - wantVis.right)) <= tol &&
          abs((int)(got.bottom - wantVis.bottom)) <= tol,
          L"还原：四边与保存时的视觉矩形一致（容差 3px，验的是 delta 换算没把小一圈）");

    TstCheckAbort();

    /* ③ 写入一条 96 DPI 的 DIP 尺寸记录，还原后实际像素应 ≈ DIP × 当前屏 DPI / 96。
         这条验的是"尺寸主口径是 DIP"：同一份记忆换到不同缩放的屏上，
         物理像素按 DPI 换算（用 GetDpiForWindow 算期望）。 */
    {
        WCHAR exe[WINSIZE_NAME_MAX] = L"";
        Check(WinSizePickExe(target, exe, WINSIZE_NAME_MAX), L"DIP 记录：拿到目标 exe 名");

        WinSizeEntry d;
        memset(&d, 0, sizeof(d));
        wcsncpy_s(d.name, WINSIZE_NAME_MAX, exe, _TRUNCATE);
        d.left = 100;              /* 10% */
        d.top  = 100;
        d.wDip = 300;
        d.hDip = 200;
        /* 快照字段：填上合理值即可（本节只验 DIP 主口径，不断言这些值）。 */
        d.dpi = WinSizePickDpi(target);
        d.maximized = 0;
        GetClassNameW(target, d.cls, WINSIZE_CLASS_MAX);
        {
            RECT dw;
            if (WinSizePickWork(target, &dw)) d.work = dw;
        }
        d.savedAt = WinSizeNowUnix();
        Check(WinSizeStorePut(&d), L"DIP 记录：Put 一条 300×200 DIP");

        /* 光标移到目标窗口中心，让 WindowFromPoint 命中它。 */
        POINT dp = { (got.left + got.right) / 2, (got.top + got.bottom) / 2 };
        SetCursorPos(dp.x, dp.y);
        Sleep(200);
        g_toasts = 0;
        WinSizeRun(dp, FALSE);
        Check(g_toasts == 1 && wcsstr(g_lastTitle, L"已还原窗口大小") != NULL,
              L"DIP 记录：还原提示成功");
        Sleep(200);

        RECT dig;
        WinSizePickVisual(target, &dig);
        const int dpi = WinSizePickDpi(target);
        const int expW = MulDiv(300, dpi, 96);
        const int expH = MulDiv(200, dpi, 96);
        const int gw = (int)(dig.right - dig.left);
        const int gh = (int)(dig.bottom - dig.top);
        wprintf(L"    当前 DPI=%d 期望 %d×%d 实际 %d×%d\n", dpi, expW, expH, gw, gh);
        Check(abs(gw - expW) <= 3 && abs(gh - expH) <= 3,
              L"DIP 记录：还原后像素 ≈ DIP × 当前屏 DPI / 96（容差 3px）");

        /* 后面两条用例还要靠 pt 找到这个窗口：窗口已经被摆到 10% 处，更新中心点。 */
        pt.x = (dig.left + dig.right) / 2;
        pt.y = (dig.top + dig.bottom) / 2;
    }

    TstCheckAbort();

    /* ④b 记录损坏：名字在、值坏 —— 还原必须报"损坏"，而不是"没设置" */
    {
        WCHAR exe2[WINSIZE_NAME_MAX] = L"";
        if (WinSizePickExe(target, exe2, WINSIZE_NAME_MAX)) {
            FILE* fp = NULL;
            if (_wfopen_s(&fp, WinSizeStorePath(), L"wb") == 0 && fp) {
                char body[512];
                sprintf_s(body, sizeof(body),
                          "[WindowSize]\r\n%ls = 1.0,2.0,abc\r\n", exe2);
                fwrite(body, 1, strlen(body), fp);
                fclose(fp);
            }
            WinSizeStoreReloadIfChanged();
            g_toasts = 0;
            WinSizeRun(pt, FALSE);
            Check(g_toasts == 1 && wcsstr(g_lastTitle, L"该窗口的记录已损坏") != NULL,
                  L"记录损坏：提示「该窗口的记录已损坏」而不是「未设置」");
        }
    }

    /* ④ 没存过：删掉记忆表再还原 */
    DeleteFileW(WinSizeStorePath());
    WinSizeStoreReloadIfChanged();
    g_toasts = 0;
    WinSizeRun(pt, FALSE);
    Check(g_toasts == 1 && wcsncmp(g_lastTitle, L"该窗口未设置", 6) == 0,
          L"未保存过：提示「该窗口未设置」");

    /* ⑤ 找不到窗口：指自己进程的窗口（TargetAt 明确排除本进程 —— 确定性最强，
       不用赌"桌面角落刚好没有别的窗口"） */
    RECT sr;
    TstCornerRect(160, 120, 2, &sr);
    WNDCLASSW swc;
    memset(&swc, 0, sizeof(swc));
    swc.lpfnWndProc   = DefWindowProcW;
    swc.hInstance     = GetModuleHandleW(NULL);
    swc.lpszClassName = L"CapEnhanceSmokeSelf";
    RegisterClassW(&swc);
    HWND self = CreateWindowW(swc.lpszClassName, L"冒烟自己",
                              WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                              (int)sr.left, (int)sr.top,
                              (int)(sr.right - sr.left), (int)(sr.bottom - sr.top),
                              NULL, NULL, swc.hInstance, NULL);
    POINT selfPt = { (int)((sr.left + sr.right) / 2), (int)((sr.top + sr.bottom) / 2) };
    if (self) {
        SetCursorPos(selfPt.x, selfPt.y);
        Sleep(200);
        g_toasts = 0;
        WinSizeRun(selfPt, FALSE);
        Check(g_toasts == 1 && wcsncmp(g_lastTitle, L"没找到窗口", 5) == 0,
              L"光标下只有本进程窗口：提示「没找到窗口」（不碰自己）");
        DestroyWindow(self);
    } else {
        Check(FALSE, L"光标下只有本进程窗口：提示「没找到窗口」（不碰自己）");
    }

    TstCheckAbort();

    /* 收尾 */
    FILE* q = NULL;
    if (_wfopen_s(&q, quitFile, L"w") == 0 && q) { fwprintf(q, L"quit\n"); fclose(q); }
    WaitForSingleObject(pi.hProcess, 3000);
    TerminateProcess(pi.hProcess, 0);
    CloseHandle(pi.hProcess);
    SetCursorPos(oldCur.x, oldCur.y);
    DeleteFileW(hwndFile);
    DeleteFileW(quitFile);

    TstSandboxClose();
    wprintf(L"\n%s (%d failure%s)\n", g_fails ? L"FAILED" : L"PASSED",
            g_fails, g_fails == 1 ? L"" : L"s");
    return g_fails ? 1 : 0;
}