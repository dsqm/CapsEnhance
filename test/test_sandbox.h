#ifndef TEST_SANDBOX_H
#define TEST_SANDBOX_H

/* ================= 测试沙盒（所有"会打扰用户会话"的测试共用） =================
   ★ 为什么需要：test_sci 真的用 SendInput 注入方向键并抢前台，test_chord 到处
   SetCursorPos / 弹探针窗口 / 还会把探针窗口最大化，wheelprobe 也建顶层窗口并
   抢前台。开发者一边跑测试一边被抢输入、光标乱跳、屏幕闪，体验极差。
   ★ 这里的约定（与 test_fails.h 一样：每个 TU 自己一份 static 实现）：
     · 屏幕左上角常驻一条小横幅，写明当前在跑哪个测试、按 Esc 立即中止；
     · 所有测试窗口都是小尺寸、贴主显示器工作区左上角（TstCornerRect 排队）；
     · 按 Esc -> 粘性标志置位，调用方显式 TstCheckAbort() 收尾并以退出码 3 结束；
       测试脚本把非 0 当失败，整套就此停下（不要改脚本的判定）。
   ★ 横幅是 WS_EX_NOACTIVATE | WS_EX_TRANSPARENT：不抢前台、对鼠标透明
     （WM_NCHITTEST 回 HTTRANSPARENT），不会挡住被测窗口的命中测试 —— 但看得见。
   ★ 收尾（TstSandboxClose）把打开时记下的光标位置与前台窗口还原回去，
     重复调用安全；正常结束与 Esc 中止走同一条收尾。
   ★ **为什么需要"滚轮垫"**：横幅是 WS_EX_NOACTIVATE | WS_EX_TRANSPARENT，
     永远拿不到焦点；而被测引擎在"快速滚动 / 持续滚动"时会用 SendInput 真的
     注入滚轮（send.c）。滚轮消息在 Windows 上发给**焦点窗口**，Win10+ 默认还
     开启"悬停时滚动不活动窗口"、此时按**光标下的窗口**投递 —— 两条路都指不到
     横幅，注入的滚轮就会落到开发者正在看的程序上（实测：测试窗口收进左上角、
     Esc 也能中止，但滚轮仍在滚前台）。所以注入前必须把焦点**和**光标都收进
     一个属于本进程、可拿焦点、收到滚轮就丢弃的窗口：TstSandboxWheelPad()。 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define TST_SANDBOX_CLASS   L"CapsEnhanceSandboxBanner"
#define TST_BANNER_W        320
#define TST_BANNER_H         72
#define TST_WHEELPAD_W      320
#define TST_WHEELPAD_H       96
#define TST_WHEELPAD_CLASS  L"CapsEnhanceSandboxWheelPad"
#define TST_WHEELPAD_TITLE  L"CapsEnhance 测试 - 滚轮垫"
#define TST_TITLE           L"CapsEnhance 测试沙盒"
#define TST_SLOT_MAX          8      /* 左上角最多排 8 格（横幅占 slot 0） */
#define TST_MARGIN            8      /* 离工作区左/上边缘的距离 */
#define TST_ABORT_EXIT        3      /* Esc 中止的退出码（脚本据此判失败） */

static HWND  g_tstBanner  = NULL;
static HWND  g_tstWheelPad = NULL;  /* 滚轮垫：懒创建，收尾销毁 */
static BOOL  g_tstOpened  = FALSE;   /* 横幅建成功过：现场（光标/前台）才需要还原 */
static BOOL  g_tstClosed  = FALSE;   /* 收尾只做一次（幂等） */
static BOOL  g_tstAborted = FALSE;   /* 粘性：Esc 被按过就不再清 */
static HWND  g_tstPrevFg  = NULL;
static POINT g_tstPrevCur = { 0, 0 };
static WCHAR g_tstName[128] = L"";
static HFONT g_tstFont    = NULL;
/* slot 高度按实际传入的 h 累加（不是固定行高）：窗口大小变了，下一格自动让开。 */
static int   g_tstSlotH[TST_SLOT_MAX];
static BOOL  g_tstSlotSet[TST_SLOT_MAX];

/* 把窗口带到前台：SetForegroundWindow 失败时退回 AttachThreadInput 老办法
   （与 test_sci.c 里 BringFront 同一套，那边已验证过在非交互桌面上也能用）。 */
static __inline void TstBringFront(HWND h) {
    if (!h || !IsWindow(h)) return;
    if (GetForegroundWindow() == h) return;
    if (SetForegroundWindow(h)) return;
    DWORD my = GetCurrentThreadId();
    HWND fg = GetForegroundWindow();
    DWORD ft = fg ? GetWindowThreadProcessId(fg, NULL) : 0;
    if (ft && ft != my && AttachThreadInput(my, ft, TRUE)) {
        SetForegroundWindow(h);
        AttachThreadInput(my, ft, FALSE);
    }
}

/* 主显示器工作区**左上角**的排队格位：左边缘对齐同一列，slot 0 是横幅。
   宽度按调用方给的 w 从左边缘往右算；顶部从上往下累加实际高度 + 8px 间隙。 */
static __inline void TstCornerRect(int w, int h, int slot, RECT* out) {
    MONITORINFO mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    POINT origin = { 0, 0 };
    HMONITOR mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    int left = 8;   /* 兜底：拿不到显示器信息时也要给出一个合法矩形 */
    int top = 8;
    if (mon && GetMonitorInfoW(mon, &mi)) {
        left = (int)mi.rcWork.left + TST_MARGIN;
        top = (int)mi.rcWork.top + TST_MARGIN;
    }
    if (slot < 0) slot = 0;
    if (slot >= TST_SLOT_MAX) slot = TST_SLOT_MAX - 1;
    for (int i = 0; i < slot; i++) {
        int hh = g_tstSlotSet[i] ? g_tstSlotH[i] : TST_BANNER_H;
        top += hh + TST_MARGIN;
    }
    g_tstSlotH[slot] = h;
    g_tstSlotSet[slot] = TRUE;
    out->left = left;
    out->top = top;
    out->right = left + w;
    out->bottom = top + h;
}

static __inline LRESULT CALLBACK TstBannerProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_NCHITTEST:
        return HTTRANSPARENT;          /* 对鼠标透明：不挡被测窗口的命中测试 */
    case WM_ERASEBKGND:
        return 1;                      /* 整块在 WM_PAINT 里画，免闪 */
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HBRUSH br = CreateSolidBrush(RGB(28, 28, 28));
        if (br) { FillRect(dc, &rc, br); DeleteObject(br); }
        SetBkMode(dc, TRANSPARENT);
        if (!g_tstFont) {
            g_tstFont = CreateFontW(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0,
                                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                    CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                    DEFAULT_PITCH | FF_DONTCARE,
                                    L"Microsoft YaHei UI");
        }
        HGDIOBJ old = g_tstFont ? SelectObject(dc, g_tstFont) : NULL;
        WCHAR line1[192];
        _snwprintf_s(line1, 192, _TRUNCATE, L"CapsEnhance 测试沙盒：%s", g_tstName);
        RECT l1 = rc;
        l1.left += 10; l1.top += 8; l1.right -= 10;
        SetTextColor(dc, RGB(255, 255, 255));
        DrawTextW(dc, line1, -1, &l1,
                  DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
        RECT l2 = rc;
        l2.left += 10; l2.top += 34; l2.right -= 10;
        SetTextColor(dc, RGB(255, 214, 102));
        DrawTextW(dc, L"按 Esc 立即中止（结束会还原光标与前台窗口）", -1, &l2,
                  DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (old) SelectObject(dc, old);
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcW(h, m, w, l);
}

/* 记住现场（前台窗口 + 光标）并建横幅。FALSE = 建不出来，调用方应跳过测试。 */
static __inline BOOL TstSandboxOpen(const wchar_t* name) {
    if (g_tstOpened) return TRUE;
    g_tstName[0] = 0;
    if (name) wcscpy_s(g_tstName, 128, name);
    GetCursorPos(&g_tstPrevCur);
    g_tstPrevFg = GetForegroundWindow();

    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc   = TstBannerProc;
    wc.hInstance     = GetModuleHandleW(NULL);
    wc.lpszClassName = TST_SANDBOX_CLASS;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return FALSE;

    RECT rc;
    TstCornerRect(TST_BANNER_W, TST_BANNER_H, 0, &rc);
    g_tstBanner = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT,
        TST_SANDBOX_CLASS, TST_TITLE, WS_POPUP | WS_VISIBLE,
        rc.left, rc.top, TST_BANNER_W, TST_BANNER_H,
        NULL, NULL, wc.hInstance, NULL);
    if (!g_tstBanner) return FALSE;
    ShowWindow(g_tstBanner, SW_SHOWNOACTIVATE);
    UpdateWindow(g_tstBanner);
    g_tstOpened = TRUE;
    return TRUE;
}

/* 滚轮垫：注入滚轮前把焦点与光标都收进我们自己的窗口。
   为什么：滚轮消息发给**焦点窗口**（Win10+ 开着"悬停滚动非活动窗口"时还按
   **光标下的窗口**投递），而沙盒横幅是 NOACTIVATE + TRANSPARENT，两条都接不住；
   引擎的 SendInput 就会把滚轮滚到开发者正在用的程序上。
   幂等：第一次调用时在横幅下一格建一个可拿焦点的小窗（没有 NOACTIVATE），
   之后只重新置前 + 收光标。窗口过程就是 DefWindowProc —— 收到滚轮什么都不做，
   天然吃掉，不会转发出去。失败返回 NULL（横幅还没开时也不建，免得没人收尾）。 */
static __inline HWND TstSandboxWheelPad(void) {
    if (!g_tstOpened) return NULL;
    if (!g_tstWheelPad || !IsWindow(g_tstWheelPad)) {
        WNDCLASSW wc;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc   = DefWindowProcW;
        wc.hInstance     = GetModuleHandleW(NULL);
        wc.lpszClassName = TST_WHEELPAD_CLASS;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return NULL;
        RECT rc;
        TstCornerRect(TST_WHEELPAD_W, TST_WHEELPAD_H, 1, &rc);
        g_tstWheelPad = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW,   /* 不透明、不 NOACTIVATE：要能拿焦点 */
            TST_WHEELPAD_CLASS, TST_WHEELPAD_TITLE, WS_POPUP | WS_VISIBLE,
            rc.left, rc.top, TST_WHEELPAD_W, TST_WHEELPAD_H,
            NULL, NULL, wc.hInstance, NULL);
        if (!g_tstWheelPad) return NULL;
        ShowWindow(g_tstWheelPad, SW_SHOWNOACTIVATE);
        UpdateWindow(g_tstWheelPad);
    }
    TstBringFront(g_tstWheelPad);       /* 失败时内部已用 AttachThreadInput 兜底 */
    SetFocus(g_tstWheelPad);            /* 焦点也要：系统关掉"悬停滚动"时只认它 */
    RECT r;
    if (GetWindowRect(g_tstWheelPad, &r))
        SetCursorPos((r.left + r.right) / 2, (r.top + r.bottom) / 2);
    return g_tstWheelPad;
}

/* 收尾：销毁横幅 + 还原光标位置 + 把原来的前台窗口抬回去。可重复调用。 */
static __inline void TstSandboxClose(void) {
    if (g_tstClosed) return;
    g_tstClosed = TRUE;
    if (g_tstWheelPad) {
        DestroyWindow(g_tstWheelPad);
        g_tstWheelPad = NULL;
    }
    if (g_tstBanner) {
        DestroyWindow(g_tstBanner);
        g_tstBanner = NULL;
    }
    if (g_tstFont) {
        DeleteObject(g_tstFont);
        g_tstFont = NULL;
    }
    if (g_tstOpened) {
        SetCursorPos(g_tstPrevCur.x, g_tstPrevCur.y);
        TstBringFront(g_tstPrevFg);
    }
}

/* Esc 被按过 -> TRUE（粘性，清不掉；中止后就不要继续断言了）。 */
static __inline BOOL TstSandboxAborted(void) {
    return g_tstAborted;
}

/* 泵消息 + 轮询 Esc（约每 15ms 查一次）。
   ★ 用 MsgWaitForMultipleObjects 等待、而不是 Sleep：Sleep 期间本线程不在
   "等消息"状态，系统会对低级钩子**直接跳过**（不是补发）—— test_chord 的注入
   事件就是这么漏记的。这里保持"等消息"状态，同时满足轮询 Esc 的节奏。 */
static __inline void TstSandboxPump(int ms) {
    if (ms < 0) ms = 0;
    ULONGLONG end = GetTickCount64() + (ULONGLONG)ms;
    for (;;) {
        ULONGLONG now = GetTickCount64();
        int left = (now < end) ? (int)(end - now) : 0;
        if (left > 0)
            MsgWaitForMultipleObjects(0, NULL, FALSE, (DWORD)(left > 15 ? 15 : left),
                                      QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (!g_tstAborted && (GetAsyncKeyState(VK_ESCAPE) & 0x8000))
            g_tstAborted = TRUE;
        if (left == 0) break;
    }
}

/* 若已中止：收尾（销毁窗口、还原光标与前台窗口）后以退出码 3 结束。
   只在调用方显式调用时动作 —— 不在消息回调里抛异常/长跳。 */
static __inline void TstCheckAbort(void) {
    if (!TstSandboxAborted()) return;
    TstSandboxClose();
    printf("[ABORT] 已按 Esc，测试中止\n");
    fflush(stdout);
    exit(TST_ABORT_EXIT);
}

#endif /* TEST_SANDBOX_H */
