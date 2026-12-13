/* ================= 窗口大小记忆：动作执行（只进主程序） =================
   一个入口两个用途（由 ActJob.enh 决定）：
     · Caps + Alt + D（增强模式）-> **保存**光标所指程序的窗口大小；
     · Caps + D（普通）          -> **还原**该程序上次保存的大小。

   目标窗口 = WindowFromPoint(pt) -> GetAncestor(GA_ROOT)。pt 是**按下那一刻**
   的光标坐标（main.c 的 PostAct 快照），不是执行时现读 —— 投递是异步的，
   等这里跑起来时光标可能已经挪走了。排除本进程 / 壳窗口 / 不可见 / 最小化；
   找不到就提示「没找到窗口」，**不回退前台窗口**（用户指哪打哪）。
   这套"什么算可用窗口 + 视觉矩形 + 工作区 + 最大化按还原态尺寸"的规则住在
   winsize_pick.c：设置页的「从当前窗口重新抓取」也用同一份。

   保存与还原的口径（见 winsize_store.h）：
     · 尺寸以 **DIP**（96 DPI 逻辑像素）为主口径，跨设备按 DPI 换算，物理观感
       接近一致；
     · 位置是视觉左上角相对工作区的千分比，换分辨率后四周间隙等比缩放；
     · 只存 exe 名 / 位置 / DIP 尺寸 / 保存时间；"这次是否按还原态尺寸抓的"
       只用来追加提示，不写进记忆。

   测量与写回的两套坐标（AltSnap 的做法）：
     · 量尺寸用**视觉边界**：DwmGetWindowAttribute(DWMWA_EXTENDED_FRAME_BOUNDS)，
       失败回退 GetWindowRect。用户看到的是带阴影/圆角外沿的那一圈。
     · 写尺寸用**窗口边界**：SetWindowPos 认的是 GetWindowRect。两者之间差
       一个 delta（视觉矩形 - 窗口矩形），每次都要按当前实测值补回去 ——
       否则每还原一次窗口就小一圈（边框被重复扣掉）。

   还原的收尾：先按当前工作区 / DPI 算出目标视觉矩形（尺寸与位置都在
   WinSizeToRect 里夹好），再换算成窗口矩形 SetWindowPos(SWP_NOZORDER|
   SWP_NOACTIVATE)（不抢前台、不改 Z 序），随后回读视觉矩形校验；容差 =
   2px × DPI 缩放，不一致重试，最多 3 次。仍不一致就弹失败提示（对方程序
   可能自己改了尺寸）。

   ★ 本文件只允许在 act.c 的**执行线程**上调用：SetWindowPos 会等对方窗口
   过程处理完位置变化，对方卡住就能把调用者拖住；主线程是低级键盘钩子的
   宿主，被占住就会丢钩子（见 act.c 文件头）。 */
#include "cap.h"
#include "winsize.h"
#include "winsize_pick.h"
#include "winsize_store.h"

#include <stdio.h>
#include <stdlib.h>   /* llabs */
#include <string.h>
#include <wchar.h>

#define WINSIZE_TRIES   3
#define WINSIZE_SETTLE  30   /* ms：每次 SetWindowPos 后等一小会儿再回读 */

/* ---------- 小工具 ---------- */

static void NameToAnsi(const WCHAR* name, char* out, int cap) {
    out[0] = 0;
    if (name)
        WideCharToMultiByte(CP_ACP, 0, name, -1, out, cap, NULL, NULL);
}

static void LogWinSize(const char* tag, const WCHAR* exe,
                       const RECT* vis, const WinSizeEntry* e, const RECT* work) {
    if (!g_recording.load()) return;
    char name[128];
    NameToAnsi(exe, name, (int)sizeof(name));
    CapLog("  [窗口大小] %s %s 视觉[%ld,%ld..%ld,%ld] "
           "DIP=%d×%d 位置=%d,%d‰ 工作区[%ld,%ld..%ld,%ld]",
           tag, name[0] ? name : "?",
           (long)vis->left, (long)vis->top, (long)vis->right, (long)vis->bottom,
           e->wDip, e->hDip, e->left, e->top,
           (long)work->left, (long)work->top, (long)work->right, (long)work->bottom);
}

/* ---------- 保存 ---------- */

static void DoSave(HWND h, const WCHAR* exe) {
    WinSizeEntry e;
    BOOL fromNormal = FALSE;
    if (!WinSizePickCapture(h, &e, &fromNormal)) {
        ToastShow(TRUE, L"保存失败", NULL, L"拿不到窗口的大小或工作区");
        return;
    }
    /* 名字 = 主程序认定的 exe 名（pick 取的是同一进程，这里只是兜底一致）。 */
    wcsncpy_s(e.name, WINSIZE_NAME_MAX, exe, _TRUNCATE);

    const BOOL existed = (WinSizeStoreFind(exe) != NULL);
    if (!WinSizeStorePut(&e)) {
        const WCHAR* why = (WinSizeStoreLastError() == WINSIZE_ERR_FULL)
                               ? L"记忆表已满（1MB 上限）"
                               : L"写入 WindowSizes.ini 失败";
        ToastShow(TRUE, L"保存失败", NULL, why);
        if (g_recording.load())
            CapLog("  [窗口大小] 保存失败 %s：%ls", "写盘", why);
        return;
    }

    WCHAR body[256];
    _snwprintf_s(body, _countof(body), _TRUNCATE, L"%d × %d DIP", e.wDip, e.hDip);
    if (fromNormal)
        wcscat_s(body, _countof(body), L"（按还原态尺寸保存）");

    ToastShow(FALSE, existed ? L"已更新窗口大小" : L"已保存窗口大小", exe, body);

    {
        /* 日志里的视觉矩形由工作区 + 位置比例 + DIP 尺寸按当前 DPI 反推。 */
        RECT work;
        if (WinSizePickWork(h, &work)) {
            const int dpi = WinSizePickDpi(h);
            const int ww = (int)(work.right - work.left);
            const int wh = (int)(work.bottom - work.top);
            RECT vis;
            vis.left = work.left + ((ww > 0) ? MulDiv(e.left, ww, WINSIZE_RATIO_SCALE) : 0);
            vis.top  = work.top  + ((wh > 0) ? MulDiv(e.top,  wh, WINSIZE_RATIO_SCALE) : 0);
            vis.right  = vis.left + MulDiv(e.wDip, dpi, 96);
            vis.bottom = vis.top  + MulDiv(e.hDip, dpi, 96);
            LogWinSize(fromNormal ? "保存(还原态)" : "保存", exe, &vis, &e, &work);
        }
    }
}

/* ---------- 还原 ---------- */

static BOOL EdgesNear(const RECT* got, const RECT* want, int tol) {
    return llabs((long long)got->left   - (long long)want->left)   <= tol
        && llabs((long long)got->top    - (long long)want->top)    <= tol
        && llabs((long long)got->right  - (long long)want->right)  <= tol
        && llabs((long long)got->bottom - (long long)want->bottom) <= tol;
}

static void DoRestore(HWND h, const WCHAR* exe) {
    const WinSizeEntry* e = WinSizeStoreFind(exe);
    if (!e) {
        ToastShow(FALSE, L"该窗口未设置", NULL, NULL);
        if (g_recording.load()) {
            char name[128];
            NameToAnsi(exe, name, (int)sizeof(name));
            CapLog("  [窗口大小] 还原跳过：%s 没有记忆", name[0] ? name : "?");
        }
        return;
    }
    /* 名字在、值坏了：这与"没存过"是两回事，必须分开报 —— 否则用户会以为
       自己从没保存过，反复重按也修不好。 */
    if (e->broken) {
        ToastShow(TRUE, L"该窗口的记录已损坏", exe, L"请重新保存一次（Caps + Alt + D）");
        if (g_recording.load()) {
            char name[128];
            NameToAnsi(exe, name, (int)sizeof(name));
            CapLog("  [窗口大小] 还原跳过：%s 的记录已损坏", name[0] ? name : "?");
        }
        return;
    }
    WinSizeEntry mem = *e;      /* 只读快照：后面重试不再碰表 */

    /* 最大化/最小化先还原：最大化窗口的位置由系统按屏算，最小化窗口的
       GetWindowRect 不是它的还原位置 —— 两种都得先变成普通窗口再摆。 */
    const BOOL wasMax = IsZoomed(h) != FALSE;
    const BOOL wasMin = IsIconic(h) != FALSE;
    if (wasMax || wasMin) {
        ShowWindow(h, SW_RESTORE);
        Sleep(60);
    }

    RECT work;
    if (!WinSizePickWork(h, &work)) {
        ToastShow(TRUE, L"调整失败", NULL, L"拿不到窗口所在显示器的工作区");
        return;
    }
    const int dpi = WinSizePickDpi(h);

    /* 目标视觉矩形：尺寸按 DIP×当前 DPI，位置按当前工作区比例；
       尺寸的 95% 上限与 100 DIP 下限、整窗夹进工作区都在这里。 */
    RECT want;
    if (!WinSizeToRect(&mem, &work, dpi, &want)) {
        ToastShow(TRUE, L"调整失败", NULL, L"保存的尺寸不可用");
        return;
    }
    /* 「只改尺寸」（设置里取消勾选「还原窗口位置」）：尺寸用算好的目标，
       位置取窗口当前的视觉左上角；只有超出工作区时才把必要的量挪回来。 */
    if (!CfgBool(CFG_RESTORE_POS)) {
        RECT curVis;
        if (WinSizePickVisual(h, &curVis)) WinSizeKeepPosition(&want, &curVis, &work);
    }

    int tol = MulDiv(2, dpi, 96);
    if (tol < 2) tol = 2;

    BOOL ok = FALSE;
    RECT got;
    memset(&got, 0, sizeof(got));
    for (int i = 0; i < WINSIZE_TRIES; i++) {
        RECT wr, cur;
        if (!GetWindowRect(h, &wr)) break;
        if (!WinSizePickVisual(h, &cur)) cur = wr;

        /* 把视觉目标换算成窗口矩形目标：delta = 视觉 - 窗口 */
        const LONG dl = cur.left   - wr.left;
        const LONG dt = cur.top    - wr.top;
        const LONG dr = cur.right  - wr.right;
        const LONG db = cur.bottom - wr.bottom;
        int x  = (int)(want.left   - dl);
        int y  = (int)(want.top    - dt);
        int w  = (int)((want.right  - want.left) - (dr - dl));
        int hh = (int)((want.bottom - want.top)  - (db - dt));
        if (w <= 0 || hh <= 0) {
            if (!WinSizePickVisual(h, &got)) GetWindowRect(h, &got);
            break;
        }

        if (!SetWindowPos(h, NULL, x, y, w, hh,
                          SWP_NOZORDER | SWP_NOACTIVATE)) {
            /* 被拒（UIPI / 对方窗口已销毁）：把当前实际尺寸带回去，
               失败提示里的"实际 ×"才有意义。 */
            if (!WinSizePickVisual(h, &got)) GetWindowRect(h, &got);
            break;
        }
        Sleep(WINSIZE_SETTLE);

        if (!WinSizePickVisual(h, &got)) {
            if (!GetWindowRect(h, &got)) break;
        }
        if (EdgesNear(&got, &want, tol)) { ok = TRUE; break; }
    }

    int gw = (int)(got.right - got.left);
    int gh = (int)(got.bottom - got.top);
    int tw = (int)(want.right - want.left);
    int th = (int)(want.bottom - want.top);

    if (ok) {
        WCHAR body[128];
        _snwprintf_s(body, _countof(body), _TRUNCATE, L"%d × %d", gw, gh);
        ToastShow(FALSE, L"已还原窗口大小", exe, body);
        LogWinSize("还原", exe, &got, &mem, &work);
    } else {
        WCHAR body[192];
        _snwprintf_s(body, _countof(body), _TRUNCATE,
                     L"实际 %d × %d（目标 %d × %d）", gw, gh, tw, th);
        ToastShow(TRUE, L"调整失败", NULL, body);
        LogWinSize("还原失败", exe, &got, &mem, &work);
    }
}

/* ---------- 入口 ---------- */

void WinSizeRun(POINT pt, BOOL save) {
    /* 先隐掉上一次的提示：它可能正盖在光标下，会让 WindowFromPoint 命中
       我们自己的浮层（那是本进程窗口，会被"排除自己"直接判成没找到）。 */
    ToastHideNow();

    HWND h = NULL;
    if (!WinSizePickTarget(pt, &h)) {
        ToastShow(FALSE, L"没找到窗口", NULL, NULL);
        if (g_recording.load())
            CapLog("  [窗口大小] %s：光标(%ld,%ld) 下没有可用窗口",
                   save ? "保存" : "还原", (long)pt.x, (long)pt.y);
        return;
    }

    WCHAR exe[WINSIZE_NAME_MAX];
    if (!WinSizePickExe(h, exe, WINSIZE_NAME_MAX)) {
        if (save) {
            ToastShow(TRUE, L"保存失败", NULL, L"拿不到目标程序的 exe 名");
        } else {
            ToastShow(FALSE, L"该窗口未设置", NULL, NULL);
        }
        if (g_recording.load())
            CapLog("  [窗口大小] 拿不到目标进程的 exe 名");
        return;
    }

    /* 每次动作之前同步一次：设置页改完文件不用重启主程序。 */
    WinSizeStoreInit();
    WinSizeStoreReloadIfChanged();

    if (save) DoSave(h, exe);
    else      DoRestore(h, exe);
}