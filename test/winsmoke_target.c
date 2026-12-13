/* 冒烟探针的"目标程序"：只负责建一个普通窗口并报出自己的 HWND。
   为什么单独一个进程：CapsEnhance 的 TargetAt 会排除本进程窗口，主程序必须
   是"别人的窗口"才肯动作 —— 这正是真实使用的形态。

   argv: target.exe <hwnd文件> <退出标志文件> <x> <y> <w> <h>
   窗口可见后把 HWND（十六进制）写进 hwnd 文件；退出标志文件出现就自己销毁。 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static WCHAR g_hwndFile[MAX_PATH] = L"";
static WCHAR g_quitFile[MAX_PATH] = L"";

static void DumpHwnd(HWND h) {
    FILE* f = NULL;
    if (_wfopen_s(&f, g_hwndFile, L"w") != 0 || !f) return;
    fwprintf(f, L"%p\n", (void*)h);
    fclose(f);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        FillRect(dc, &ps.rcPaint, (HBRUSH)GetStockObject(WHITE_BRUSH));
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_TIMER) {
        FILE* f = NULL;
        if (_wfopen_s(&f, g_quitFile, L"r") == 0 && f) {
            fclose(f);
            DestroyWindow(h);
        }
        return 0;
    }
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}

static void DpiAware(void) {
    HMODULE u = GetModuleHandleW(L"user32.dll");
    if (!u) return;
    typedef BOOL(WINAPI* FnCtx)(HANDLE);
    FnCtx f = (FnCtx)GetProcAddress(u, "SetProcessDpiAwarenessContext");
    if (f && f((HANDLE)-4)) return;      /* Per-Monitor V2：与主程序同一坐标空间 */
    SetProcessDPIAware();
}

int wmain(int argc, wchar_t** argv) {
    DpiAware();
    if (argc < 7) {
        fwprintf(stderr, L"usage: target.exe <hwndfile> <quitfile> <x> <y> <w> <h>\n");
        return 2;
    }
    wcsncpy_s(g_hwndFile, MAX_PATH, argv[1], _TRUNCATE);
    wcsncpy_s(g_quitFile, MAX_PATH, argv[2], _TRUNCATE);
    int x = _wtoi(argv[3]), y = _wtoi(argv[4]);
    int w = _wtoi(argv[5]), h = _wtoi(argv[6]);

    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = GetModuleHandleW(NULL);
    wc.lpszClassName = L"CapEnhanceSmokeTarget";
    wc.hCursor       = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    if (!RegisterClassW(&wc)) return 2;

    HWND win = CreateWindowW(wc.lpszClassName, L"窗口大小冒烟目标",
                             WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                             x, y, w, h, NULL, NULL, wc.hInstance, NULL);
    if (!win) return 2;

    DumpHwnd(win);
    SetTimer(win, 1, 100, NULL);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
