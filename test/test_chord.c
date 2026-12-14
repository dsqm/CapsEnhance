/* ============================================================
   和弦引擎回归测试：直接调用底层钩子进程，注入按键序列，
   用另一个捕获钩子统计软件真实注入的方向键/Shift。
   覆盖：模式修饰（增强=Alt、位移=F）在"按键乱序到达"下仍正确、
   长按重复/松手补齐、原生按词跳转按键序列，
   以及"Caps+滚轮 = 快速滚动（倍数）"、"Caps+Alt+滚轮 = 持续滚动"
   （都用注入计数钩子观测），"Caps+Shift+滚轮 = 横向滚动"
   （真实 Shift 决定轴向，且钩子吞掉物理格）。
   注意：引擎只问"某个模式是否生效"，从不判断按的是哪个键 ——
   键位表在 keymap.c，激活键是编译期常量（场景S验证"配置里写了也忽略"）。
   ============================================================ */
#define WinMain __CapsEnhanceRealWinMain_Unused
#include "cap.h"
#include "keymap_table.h"   /* 与帮助程序共用同一份键位表：这里顺带守着"文案不缺" */
/* ---- 托盘菜单桩（生产版是 main.c 里那个 static TrayShowMenu）----
   真实现要 CreatePopupMenu + TrackPopupMenu，会**阻塞地弹出一个真菜单**等用户点：
   本测试既不该弹窗，也不该被它挂住消息循环，所以桩成"记账 + 立刻返回"。
   场景AJ 靠它钉住"点气泡不许弹菜单、点图标必须弹菜单"这两条相反的接线。

   做法：include main.c 之前 `#define CAPS_NO_TRAY_MENU`，main.c 里那个定义被门控
   整段跳过，于是 `WM_TOGGLE_TRAY` 里的 `TrayShowMenu()` 调用**指的就是下面这个同名
   static 函数**（同一个 TU，先声明先见，定义在 include 之后）。
   不去 macro 改名的原因：所有源文件都按 /TP 当 C++ 编，而 C++ 里 static 函数
   同名重定义是 C2084"已有主体"，改名/覆盖那条路走不通。门控只围定义，不动调用点，
   也就没有"调用点被宏改成一个名字、桩又得叫那个名字"的连锁。 */
#define CAPS_NO_TRAY_MENU
static void TrayShowMenu(void);   /* 先声明：main.c 里的调用点见到的就是它 */
static BOOL g_menuOpen = FALSE;

#include "main.c"
#undef WinMain
static void TrayShowMenu(void) { g_menuOpen = !g_menuOpen; }
/* ---- 输入法切换桩（src/ime.c 不进本测试）----
   真实现会向**别的进程**的 IME 窗口发 3 条消息 —— 那既不是本测试要验的东西，
   也会让"单击 Caps"这类用例依赖机器上装了什么输入法。所以这里桩成"记账"：
   只记收到了哪些请求，于是 hook.c 里的**单击判定**可以在没有真实输入法的前提下
   被测到（它才是这里唯一的新逻辑）。 */
static int g_imeReq[IME_KEY_COUNT];
void ImeRequest(int key) {
    if (key >= 0 && key < IME_KEY_COUNT) g_imeReq[key]++;
}
void ImeLaneStart(void) { }
void ImeLaneStop(void)  { }
static void ResetImeRec(void) {
    for (int i = 0; i < IME_KEY_COUNT; i++) g_imeReq[i] = 0;
}
#include "hook.c"
#include "send.c"      /* hook.c 的 SendActOnce 现在走统一发送模块 */
#include "act.c"       /* 动作实际由执行线程完成：本测试要能起/停/等它 */
#include <stdio.h>
#include "test_fails.h"   /* 失败项清单：汇总时再列一遍，省得往上翻 */
#include "test_sandbox.h" /* 左上角横幅 + 小窗槽位 + Esc 中止（本测会动光标/前台） */

/* 按词跳转桩：本测试只验证模式修饰/补齐/自动滚动，不测文本解析。
   g_slowJumpMs != 0 时模拟"真按词跳转要几百毫秒"（同步 IPC + COM 往返），
   供场景AC构造"跳词占住执行线程时又按键"的确定性时序。
   直接 Sleep（不泵消息）：它跑在工作线程上，要模拟的正是"这条请求占住
   执行线程"，主线程在别的线程上照常泵消息、投递请求。 */
static LONGLONG g_slowJumpMs = 0;
int NavJump(int dir, BOOL shift) {
    (void)dir; (void)shift;
    if (g_slowJumpMs > 0) Sleep((DWORD)g_slowJumpMs);
    return 0;
}
void NavProbe(void) { /* 诊断探测：本测试桩掉 */ }
void NavBaseInfo(void) { /* 启动基线采集：本测试桩掉 */ }
void NavBaseAppendLine(const WCHAR* t) { (void)t; }   /* main.c 往基线追加 DPI 自检行 */
void NavSelTrackReset(void) { /* 选区锚跟踪：本测试桩掉 */ }
long long NavFocusCaret(void) { return -1; }   /* 光标回读只给诊断日志用，本测试没有真编辑器 */
/* WPS 通道桩（真实现要链接 wps.c/bridge.c，本测试不链）：
   WinMain 里那三个入口 —— --bridge 子进程模式（BrParseChildSwitch）、
   退出时关桥（WpsBridgeShutdown）、以及 wps.c 的桥服务函数 —— 桩掉即可 */
int  WpsBridgeServe(unsigned long pid, unsigned long seq) { (void)pid; (void)seq; return 0; }
BOOL BrParseChildSwitch(DWORD* pid, DWORD* seq) { (void)pid; (void)seq; return FALSE; }
void WpsBridgeShutdown(void) { }

/* ---- 按键帮助桩（src/help.c 不进本测试）----
   真实现会 CreateProcess 拉起 CapsEnhanceHelp.exe、还要跨进程发消息 —— 
   本测试既不该弹窗，也不该在别人机器上找那个 exe。桩成"记账"：
   只记开/关次数与顺序，用来钉"帮助窗口的寿命 = 这个和弦"这条语义
   （按下开、抬起关、松开 Caps 也关）。 */
static int g_helpShow = 0, g_helpHide = 0;
void HelpShow(void) { g_helpShow++; }
void HelpHide(void) { g_helpHide++; }
void HelpTick(void) { }
static void ResetHelpRec(void) { g_helpShow = 0; g_helpHide = 0; }

/* ---- 窗口信息弹窗桩（src/info.c 不进本测试）----
   真实现会 CreateProcess 拉起 CapsEnhanceInfo.exe，还要对账送达目标 HWND；
   本测试既不弹窗也不起进程，只记"请求了几次"，用来钉 C+F5 的接线与单发语义。 */
static int g_infoOpen = 0;
void InfoOpen(HWND target) { (void)target; g_infoOpen++; }
void InfoTick(void) { }
BOOL InfoHandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
    (void)msg; (void)wp; (void)lp; return FALSE;
}
static void ResetInfoRec(void) { g_infoOpen = 0; }

/* ---- 控件复制桩（src/textgrab.c 与 src/toast.c 不进本测试）----
   真实现要跨进程查无障碍树、重试、抢剪贴板，还要在另一条线程上建分层窗口 ——
   本测试既不查真实的树（CI 上没有稳定的 UI 可查），也不该动剪贴板与屏幕。
   桩成记账之后，能离线钉住的全是**接线语义**：C 只接这一个动作、单发、
   不发键、目标坐标取"按下那一刻"的光标（见场景 AK）。 */
static int   g_grabRun = 0;
static POINT g_grabPt;
void TextGrabRun(POINT pt) { g_grabRun++; g_grabPt = pt; }
void ToastShow(BOOL fail, const WCHAR* title, const WCHAR* meta, const WCHAR* body) {
    (void)fail; (void)title; (void)meta; (void)body;
}
void ToastHideNow(void) { }
static void ResetGrabRec(void) { g_grabRun = 0; g_grabPt.x = g_grabPt.y = 0; }

/* ---- 纯文本粘贴桩（src/plainpaste.c 不进本测试）----
   真实现要抢全局剪贴板、把内容收成纯文本写回、再注入粘贴键 —— 本测试既不读
   也不改这台机器的剪贴板，更不该往别的程序里打字。桩成记账之后，能离线钉住
   的全是**接线语义**：V 只接这一个动作、单发、不发键、目标窗口取"按下那一刻"
   的前台窗口（见场景 AL）。 */
static int  g_pasteRun = 0;
static HWND g_pasteHwnd = NULL;
void PlainPasteRun(HWND target) { g_pasteRun++; g_pasteHwnd = target; }
static void ResetPasteRec(void) { g_pasteRun = 0; g_pasteHwnd = NULL; }

/* ---- 窗口大小记忆桩（src/winsize.c 不进本测试）----
   真实现要量 DWM 视觉边界、跨进程 SetWindowPos、读写 WindowSizes.ini；
   本测试既不该真的挪窗口，也不该动磁盘。桩成记账之后，能离线钉住的是
   **接线语义**：D 只接这一个动作、单发、不发键、目标坐标取"按下那一刻"
   的光标，以及增强模式（Alt）决定 save=TRUE/FALSE（见场景 AQ）。 */
static int   g_winSizeRun = 0;
static POINT g_winSizePt;
static BOOL  g_winSizeSave = FALSE;
void WinSizeRun(POINT pt, BOOL save) {
    g_winSizeRun++;
    g_winSizePt = pt;
    g_winSizeSave = save;
}
static void ResetWinSizeRec(void) {
    g_winSizeRun = 0;
    g_winSizePt.x = g_winSizePt.y = 0;
    g_winSizeSave = FALSE;
}



/* ---- 捕获钩子：记录注入的完整事件序列（按下/抬起），并可统计次数 ---- */
typedef struct { int vk; int n; } Rec;
static Rec g_rec[256]; static int g_recN = 0;
/* 事件序列：验证发送顺序用（如 Ctrl 必须先于方向键按下、后于方向键抬起） */
typedef struct { int vk; int up; } Ev;
static Ev g_seq[512]; static int g_seqN = 0;
static void RecAdd(int vk, int up) {
    if (!up) {
        for (int i = 0; i < g_recN; i++)
            if (g_rec[i].vk == vk) { g_rec[i].n++; return; }
        if (g_recN < 256) { g_rec[g_recN].vk = vk; g_rec[g_recN].n = 1; g_recN++; }
    }
    if (g_seqN < 512) { g_seq[g_seqN].vk = vk; g_seq[g_seqN].up = up; g_seqN++; }
}
LRESULT CALLBACK CapProc(int n, WPARAM w, LPARAM l) {
    if (n == HC_ACTION) {
        KBDLLHOOKSTRUCT *p = (KBDLLHOOKSTRUCT*)l;
        if (p->flags & LLKHF_INJECTED) {
            BOOL down = (w == WM_KEYDOWN || w == WM_SYSKEYDOWN);
            BOOL upEv = (w == WM_KEYUP   || w == WM_SYSKEYUP);
            if (down || upEv) RecAdd((int)p->vkCode, !down);
        }
    }
    return CallNextHookEx(NULL, n, w, l);
}
static int CountVk(int vk) {
    for (int i = 0; i < g_recN; i++) if (g_rec[i].vk == vk) return g_rec[i].n;
    return 0;
}
/* 事件序列里某个 (vk, up) 的索引；找不到返回 -1 */
static int SeqIdx(int vk, int up) {
    for (int i = 0; i < g_seqN; i++)
        if (g_seq[i].vk == vk && g_seq[i].up == up) return i;
    return -1;
}
static void ResetRec(void) { g_recN = 0; g_seqN = 0; }

/* ---- 滚轮注入计数钩子（场景Q/T 用）----
   统计"我们注入出去的滚轮事件"格数与方向和，纵轴与横轴各一套。这**不是**生产
   那个 LowLevelMouseProc（它做决策），所以不存在"注入事件被自己再放大"的风险。 */
static int g_wheelInj = 0;     /* 注入的**纵轴**事件条数 */
static int g_wheelSum = 0;     /* 注入的纵轴 delta 之和（方向也在这里） */
static int g_whInj = 0;        /* 注入的**横轴**事件条数 */
static int g_whSum = 0;        /* 注入的横轴 delta 之和（正=右，负=左） */
static void ResetWheelRec(void) { g_wheelInj = 0; g_wheelSum = 0; g_whInj = 0; g_whSum = 0; }
LRESULT CALLBACK WheelCapProc(int n, WPARAM w, LPARAM l) {
    if (n == HC_ACTION && (w == WM_MOUSEWHEEL || w == WM_MOUSEHWHEEL)) {
        const MSLLHOOKSTRUCT* m = (const MSLLHOOKSTRUCT*)l;
        if (m && (m->flags & LLMHF_INJECTED)) {
            int d = (int)(short)HIWORD(m->mouseData);
            if (w == WM_MOUSEWHEEL) { g_wheelInj++; g_wheelSum += d; }
            else                    { g_whInj++;    g_whSum    += d; }
        }
    }
    return CallNextHookEx(NULL, n, w, l);
}

/* ---- 仿真工具 ---- */
static void Key(int vk, BOOL down) {
    KBDLLHOOKSTRUCT ks; memset(&ks, 0, sizeof(ks));
    ks.vkCode = (DWORD)vk; ks.flags = 0;
    LowLevelKeyboardProc(HC_ACTION,
        down ? WM_KEYDOWN : WM_KEYUP, (LPARAM)&ks);
}
/* 系统键路径：真实 Alt 的按下/抬起是 WM_SYSKEYDOWN / WM_SYSKEYUP */
static void KeyAlt(int vk, BOOL down) {
    KBDLLHOOKSTRUCT ks; memset(&ks, 0, sizeof(ks));
    ks.vkCode = (DWORD)vk; ks.flags = 0;
    LowLevelKeyboardProc(HC_ACTION,
        down ? WM_SYSKEYDOWN : WM_SYSKEYUP, (LPARAM)&ks);
}

/* ---- 场景 X/Z 用：把钩子过程当**函数**调用，并观察它的返回值 ----
   返回值 1 = 吞掉（不外泄给系统），0 = 放行。这是验证"吞/放必须成对"的
   唯一可靠手段（Alt 卡键的根因就是 down 与 up 被区别对待）。

   同时维护一份"系统看到的状态"：本测试是直接调钩子过程的，系统对伪造事件
   一无所知，而生产代码要靠"系统是否也认为该键按着"来区分真按与残留。
   所以这里按钩子的返回值模拟系统：**放行才等于系统看到了**。
   （hook.c 的 SysKeyHeld 通过函数指针替换成 TestSysHeld。） */
static BYTE t_sys[256];
static BOOL TestSysHeld(int vk) { return vk >= 0 && vk < 256 && t_sys[vk]; }
static LRESULT Sim(int vk, BOOL down) {
    KBDLLHOOKSTRUCT ks; memset(&ks, 0, sizeof(ks));
    ks.vkCode = (DWORD)vk; ks.flags = 0;
    LRESULT r = LowLevelKeyboardProc(HC_ACTION,
        down ? WM_KEYDOWN : WM_KEYUP, (LPARAM)&ks);
    if (r == 0 && vk >= 0 && vk < 256) t_sys[vk] = (BYTE)(down ? 1 : 0);
    return r;
}

/* ---- 取走钩子投递的滚轮请求 ----
   这里**不**去数"目标窗口收到了几条 WM_MOUSEWHEEL"：滚轮消息的落点取决于
   焦点窗口 / 光标下方的窗口（还受系统"悬停滚动非活动窗口"设置影响），让测试
   依赖系统把消息派发到哪个窗口是不稳的 —— 实测 10 次里有 1 次因为光标被挪开
   而完全收不到。
   改成验证**钩子的决策**：它该不该投递请求、投递的参数对不对，以及**有没有
   吞掉物理那一格**（返回 1）。这部分完全在本进程内可观测，稳定。 */
static BOOL TakeWheelAccel(int* delta, int* mul) {
    MSG m;
    if (PeekMessageW(&m, g_mainWnd, WM_WHEEL_ACCEL, WM_WHEEL_ACCEL, PM_REMOVE)) {
        if (delta) *delta = (int)m.wParam;
        if (mul)   *mul   = (int)m.lParam;
        return TRUE;
    }
    return FALSE;
}
/* 取走钩子投递的"持续滚动"请求。 */
static BOOL TakeWheelEnh(int* delta) {
    MSG m;
    if (PeekMessageW(&m, g_mainWnd, WM_WHEEL_ENH, WM_WHEEL_ENH, PM_REMOVE)) {
        if (delta) *delta = (int)m.wParam;
        return TRUE;
    }
    return FALSE;
}
/* 取走钩子投递的**横向**滚动请求（Caps+Shift+滚轮）。 */
static BOOL TakeWheelHAccel(int* delta, int* mul) {
    MSG m;
    if (PeekMessageW(&m, g_mainWnd, WM_WHEEL_HACCEL, WM_WHEEL_HACCEL, PM_REMOVE)) {
        if (delta) *delta = (int)m.wParam;
        if (mul)   *mul   = (int)m.lParam;
        return TRUE;
    }
    return FALSE;
}
/* 模拟硬件滚轮：直接喂给生产用的鼠标钩子过程（flags=0 表示非注入），
   返回钩子的判定（1 = 这一格被吞掉，事件不再往下传）。
   注意只模拟"钩子的判断"，不会真的产生那原始一格。 */
static LRESULT Wheel(int delta, DWORD flags) {
    MSLLHOOKSTRUCT ms; memset(&ms, 0, sizeof(ms));
    ms.mouseData = (DWORD)(USHORT)(SHORT)delta << 16;   /* 高字是滚轮增量 */
    ms.flags = flags;
    return LowLevelMouseProc(HC_ACTION, WM_MOUSEWHEEL, (LPARAM)&ms);
}
/* 横轴滚轮（WM_MOUSEHWHEEL）：高字同样是增量。
   为什么单独一个入口：触控板的双指滑动会**两个轴都报**，而横轴事件过去不在
   控制杆分支里（它会一路落到"新输入 -> 打断"）—— 是"按住 Caps+Alt 滚一下就停"
   的怀疑来源之一。 */
static LRESULT WheelH(int delta, DWORD flags) {
    MSLLHOOKSTRUCT ms; memset(&ms, 0, sizeof(ms));
    ms.mouseData = (DWORD)(USHORT)(SHORT)delta << 16;
    ms.flags = flags;
    return LowLevelMouseProc(HC_ACTION, WM_MOUSEHWHEEL, (LPARAM)&ms);
}
/* 日志文件的当前大小（不存在返回 -1）。
   用途：验证"日志只在 C+` 记录模式下生成"这条契约 —— 判定用**文件大小有没有
   变化**，比读内容简单也更准（读内容还要处理编码与轮转）。 */
static LONGLONG LogSize(void) {
    WCHAR p[MAX_PATH];
    log_path(p, MAX_PATH);                 /* main.c 里的静态函数，本 TU 可见 */
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(p, GetFileExInfoStandard, &d)) return -1;
    return ((LONGLONG)d.nFileSizeHigh << 32) | (LONGLONG)d.nFileSizeLow;
}
/* 指定那份日志里是否出现过 needle（逐行 strstr）。
   日志内容按 UTF-8 写，而本 TU 用 /utf-8 编译，所以源码里的中文字面量可以直接比 ——
   场景AN 要钉住"哪几行必须出现在记录里"，没有这个就只能数文件大小。 */
static BOOL LogHasIn(const WCHAR* path, const char* needle) {
    FILE* fp = NULL;
    if (!path || !path[0] || _wfopen_s(&fp, path, L"rb") != 0 || !fp) return FALSE;
    char line[1024];
    BOOL hit = FALSE;
    while (!hit && fgets(line, sizeof(line), fp))
        if (strstr(line, needle)) hit = TRUE;
    fclose(fp);
    return hit;
}
/* 找到含 needle 的那一行，把整行拷进 out（场景AP 要看行首那截）。
   与 LogHasIn 同一套逐行比对，只是多带一份内容出来。 */
static BOOL LogLineWith(const WCHAR* path, const char* needle, char* out, size_t cap) {
    if (out && cap) out[0] = 0;
    FILE* fp = NULL;
    if (!path || !path[0] || !out || !cap) return FALSE;
    if (_wfopen_s(&fp, path, L"rb") != 0 || !fp) return FALSE;
    char line[1024];
    BOOL hit = FALSE;
    while (!hit && fgets(line, sizeof(line), fp)) {
        if (strstr(line, needle)) {
            strncpy_s(out, cap, line, _TRUNCATE);
            hit = TRUE;
        }
    }
    fclose(fp);
    return hit;
}

/* 行首是不是 `<YYYY-MM-DD> ` 这个形状。
   只判形状、不跟"今天"比：跨零点那一下正好写日志时，比日期反而会飘；
   这里要钉的是"日期在行首、格式完整"，具体日期由文件名负责。 */
static BOOL IsDatePrefix(const char* s) {
    if (!s) return FALSE;
    for (int i = 0; i < 10; i++) {
        if (i == 4 || i == 7) { if (s[i] != '-') return FALSE; }
        else if (s[i] < '0' || s[i] > '9') return FALSE;
    }
    return s[10] == ' ';
}
/* 模拟鼠标的其它动作（按键按下/抬起、移动、横滚轮）。
   持续滚动的"按任意键（含鼠标）终止"规则要靠它来验。 */
static LRESULT MouseEv(UINT msg, DWORD flags) {
    MSLLHOOKSTRUCT ms; memset(&ms, 0, sizeof(ms));
    ms.flags = flags;
    return LowLevelMouseProc(HC_ACTION, msg, (LPARAM)&ms);
}
/* 拖拽相关用例用：带**坐标**的鼠标事件（拖拽按 pt 找窗口，必须能指定位置）。
   flags=0 表示非注入（生产钩子对注入事件一律放行）。 */
static LRESULT MousePt(UINT msg, POINT pt) {
    MSLLHOOKSTRUCT ms; memset(&ms, 0, sizeof(ms));
    ms.pt = pt;
    ms.flags = 0;
    return LowLevelMouseProc(HC_ACTION, msg, (LPARAM)&ms);
}
/* 排干所有待处理消息（含残留 TIMER/TRIG） */
static void Sink(void) {
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&m);
}

/* 一边等一边泵：**用 MsgWaitForMultipleObjects，不要用 Sleep**。
   Sleep 期间本线程不在"等消息"状态，系统对低级钩子的处理是**直接跳过**
   （不是延后补发）—— 于是"另一个线程注入、本线程钩子捕获"的事件会时有时无
   地被漏记，断言就飘（实测 12 次里飘 1 次，表现为 LSHIFT 一次都没记到）。
   MsgWait 是真正的等消息状态，钩子能在第一时间被调用。 */
static void SinkWait(int ms) {
    MSG m;
    MsgWaitForMultipleObjects(0, NULL, FALSE, (DWORD)ms, QS_ALLINPUT);
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&m);
}
/* 场景AK 拉起的滚轮探针进程句柄。
   为什么要在这里盯着它：探针自己也接了沙盒，按 Esc 时它会先收尾、以自己的
   "打开时现场"还原光标/前台 —— 那份现场是**测试中途**的状态。若父进程不等它
   就抢先还原，父子两次还原的顺序会决定最终落在哪儿（实测会落到测试中途的
   光标与前台窗口）。等子进程退出后再由父进程还原，最终状态才是跑测试之前的。 */
static HANDLE g_probeProc = NULL;

/* 只泵消息，不等待执行线程：时序敏感的场景（"按下后马上抬手"）靠它 ——
   一旦在这里等执行线程，异步发送的完成时刻就被改了，测的东西也变了。
   需要等发送做完时，在断言前单独调 Drain()。
   用 SinkWait 而不是 Sleep：要一直在"等消息"状态，钩子才不会漏记注入事件。
   沙盒的泵同样用 MsgWaitForMultipleObjects（内部），并顺带轮询 Esc ——
   任何场景中途按 Esc 都能立刻收尾退出，不必等它跑到下一个场景。 */
static void Pump(int ms) {
    TstSandboxPump(ms);
    Sink();   /* 收尾：把压着的 TIMER 也处理掉 */
    if (TstSandboxAborted() && g_probeProc)
        WaitForSingleObject(g_probeProc, 2000);   /* 让子进程先走完自己的收尾 */
    TstCheckAbort();
}

/* 等执行线程把当前场景的动作做完，并把注入事件"看全"。 */
static void Drain(void) {
    for (int i = 0; i < 3000 && ActInFlight() != 0; i++)
        SinkWait(1);
    /* 再等一段：注入事件到达本线程的钩子有延迟（本机实测可达 ~60ms） */
    ULONGLONG end = GetTickCount64() + 200;
    while (GetTickCount64() < end)
        SinkWait(1);
}

/* 把一条托盘回调送进主窗口（场景AJ）。
   必须走 **PostMessage**：真的 WM_TOGGLE_TRAY 是 explorer 收到通知区的鼠标事件后
   Post 过来的（见 test/traymemtest.c），Post 与 Send 都进同一个 WndProc，
   但 Send **同步跑完** —— 想在"消息到达/被处理"这个观察点上做断言，
   同步 Send 会让它恰好在断言之前消化掉，于是测出来的永远是"什么都没发生"。 */
static void TrayClick(WPARAM lp) {
    PostMessageW(g_mainWnd, WM_TOGGLE_TRAY, 1, lp);
}

/* 场景收尾：松开 C、泵完消息，再等执行线程把注入做完 */
#define END_SCENE() do { Key(CLI_CAPS, FALSE); Pump(50); Drain(); } while (0)

/* 场景间复位：清引擎状态与残留消息，保证场景相互独立 */
static void Reset(void) {
    /* ModHoldReset 一次清掉全部"按住状态"：C / 真实 Shift / 模式位图 /
       探测闩锁 / 吞放记账 / Caps 会话标记。场景之间必须彼此独立，
       否则上一场景残留的记账会让下一场景的吞放断言飘。 */
    ModHoldReset();
    g_actEnh = FALSE; g_actShf = FALSE; g_btnCount = 0;
    ActAutoScrollStop();     /* 上一场景可能还在自动滚动：先停，避免尾流串到下一场景 */
    memset((void*)g_phys, 0, sizeof(g_phys));   /* 物理按键表也归零 */
    memset(t_sys, 0, sizeof(t_sys));            /* 模拟的"系统状态"也归零 */
    PostMessageW(g_mainWnd, WM_CAPS_DOWN, 0, 0);  /* → ResetEngine：清 active + 停表 + 丢尾流 */
    Sink();
    Drain();   /* 等上一场景的尾巴收干净，否则残留注入会被算进下一场景 */
    ResetRec();
}

static int fails = 0;

/* 写一份临时 ini 供 ConfigLoadFrom 用（场景O：超限改道的契约验证）。
   ConfigLoadFrom 会先把所有项复位成缺省再应用文件内容，所以每写必"干净"。 */
static void WriteChordIni(const char* body) {
    FILE* f = NULL;
    if (fopen_s(&f, "obj/test/chordtest.ini", "wb") == 0 && f) {
        fputs(body, f);
        fclose(f);
    }
}
#define CHECK(cond, name) do { \
    if (cond) printf("  [OK]   %s\n", name); \
    else      { printf("  [FAIL] %s   (captured: ", name); \
               for(int __i=0;__i<g_recN;__i++) printf("%d:%d ",g_rec[__i].vk,g_rec[__i].n);\
               printf(")\n"); TfAddFail(name); fails++; } } while (0)


/* ---- AF 段的前置条件：探测点必须真的落在我们自己的窗口上 ----
   drag 场景用 WindowFromPoint 找被拖对象，所以桌面上任何盖住探测点的**置顶**窗口
   （帮助浮层、别的工具）都会让它找到别人 —— 表现就是"拖拽相关断言
   整片红"，而代码完全正常（本地笔记里记过这条假红）。
   按本文件既有的做法（见 AE 段的"多显示器找不到就跳过"）：先把自己的窗口重新提到
   置顶带最上面复测；实在被盖住就打印 [SKIP] 并跳过依赖该点的断言，而不是拿环境
   问题报 FAIL —— 假红比不测更贵，它会让人去改没坏的代码。 */
static HWND RootAtPoint(POINT pt) {
    HWND h = WindowFromPoint(pt);
    return h ? GetAncestor(h, GA_ROOT) : NULL;
}

static void ClassNameNarrow(HWND h, char* out, int cap) {
    WCHAR w[128] = L"";
    out[0] = 0;
    if (!h) return;
    if (!GetClassNameW(h, w, 128)) return;
    WideCharToMultiByte(CP_ACP, 0, w, -1, out, cap, NULL, NULL);
    out[cap - 1] = 0;
}

static BOOL EnsurePointOnSelf(HWND self, POINT pt, const char* what) {
    for (int i = 0; i < 5; i++) {
        HWND at = RootAtPoint(pt);
        char cls[128];
        if (at == self) return TRUE;
        ClassNameNarrow(at, cls, 128);
        printf("       (%s: 探测点 (%ld,%ld) 上是 %s class=[%s]，重新置顶重试 %d)\n",
               what, (long)pt.x, (long)pt.y, at ? "别的窗口" : "桌面", cls, i + 1);
        ShowWindow(self, SW_HIDE);
        ShowWindow(self, SW_SHOWNOACTIVATE);
        SetWindowPos(self, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        Pump(20);
    }
    {
        HWND at = RootAtPoint(pt);
        char cls[128];
        if (at == self) return TRUE;
        ClassNameNarrow(at, cls, 128);
        printf("  [SKIP] %s：探测点 (%ld,%ld) 被 %s class=[%s] 盖住，"
               "跳过依赖该点的拖拽断言（环境问题，不是代码坏了）\n",
               what, (long)pt.x, (long)pt.y, at ? "别的窗口" : "桌面", cls);
    }
    return FALSE;
}

/* AF 的 ⑤⑥：黑名单透传 + 正常拖拽跟随位移。
   抽成函数是为了让"探测点被盖住"时整体跳过，而不是把一大段塞进 if 里再嵌两层缩进。 */
static void AfDragChecks(HWND w, POINT in, RECT r0) {
    /* 准备期间窗口若被别的东西挪过（shell 整理窗口、别的工具），r0/in 就已经是
       过时基准了 —— 以**现在**的矩形为准重算，否则断言比的是一个不存在的位置。 */
    RECT rn;
    if (GetWindowRect(w, &rn) && (rn.left != r0.left || rn.top != r0.top)) {
        printf("       (AF: 准备期间窗口被挪过 (%ld,%ld)->(%ld,%ld)，按新位置重算)\n",
               (long)r0.left, (long)r0.top, (long)rn.left, (long)rn.top);
        in.x += (int)(rn.left - r0.left);
        in.y += (int)(rn.top - r0.top);
        r0 = rn;
    }

    /* ⑤ 类名条目：命中后左键**原样透传**（不接管、不进入拖拽） */
    WriteChordIni("[DragWindowBlacklist]\r\nCapsEnhanceDragProbe\r\n");
    ConfigLoadFrom(L"obj/test/chordtest.ini");
    Key(CLI_CAPS, TRUE); Pump(2);
    CHECK(MousePt(WM_LBUTTONDOWN, in) == 0,
          "AF: 黑名单（类名条目）-> 左键透传，不接管");
    CHECK(!DragActive(), "AF: 黑名单 -> 不进入拖拽");
    Key(CLI_CAPS, FALSE); Pump(2);

    /* ⑥ 正常拖拽：down 吞掉 + 窗口跟随位移 + up 吞掉并收手 */
    WriteChordIni("[General]\r\n");      /* 清掉黑名单（回内置默认） */
    ConfigLoadFrom(L"obj/test/chordtest.ini");
    Key(CLI_CAPS, TRUE); Pump(2);
    POINT p1 = in;
    CHECK(MousePt(WM_LBUTTONDOWN, p1) == 1, "AF: 接管 -> 吞掉左键按下");
    CHECK(DragActive(), "AF: 拖拽已开始");

    POINT p2 = { p1.x + 100, p1.y + 80 };
    MousePt(WM_MOUSEMOVE, p2);
    RECT want = { r0.left + 100, r0.top + 80,
                  r0.left + 100 + (r0.right - r0.left),
                  r0.top + 80 + (r0.bottom - r0.top) };
    BOOL moved = FALSE;
    RECT r = { 0, 0, 0, 0 };   /* 给下面那条诊断打印兜底，/W4 要求 */
    /* 上限 2s：位置一变就退出。给慢机器留余量 —— 落点由执行线程异步应用
       （SWP_ASYNCWINDOWPOS），600ms 在负载高的 CI 机器上不够花。 */
    for (int i = 0; i < 200 && !moved; i++) {
        Pump(10);
        GetWindowRect(w, &r);
        moved = (r.left == want.left && r.top == want.top);
    }
    if (!moved) {
        char cls[128];
        ClassNameNarrow(RootAtPoint(in), cls, 128);
        printf("       (期望左上 (%ld,%ld)，实际 (%ld,%ld)；DragActive=%d；"
               "探测点上 class=[%s])\n",
               (long)want.left, (long)want.top, (long)r.left, (long)r.top,
               (int)DragActive(), cls);
    }
    CHECK(moved, "AF: 窗口跟随光标位移（+100,+80）");

    CHECK(MousePt(WM_LBUTTONUP, p2) == 1, "AF: 吞掉左键抬起（与按下配对）");


    Pump(200);
    CHECK(!DragActive(), "AF: 抬起后拖拽结束");
    GetWindowRect(w, &r);
    CHECK(r.left == want.left && r.top == want.top,
          "AF: 结束后停在最后一次落点上");

    Pump(60);
    Key(CLI_CAPS, FALSE); Pump(2);
}

/* 场景AE 用：找一块**不是** `self` 的显示器，输出它工作区的中心点。
   找不到（本项目最常见的单显示器机器）时 `*found = FALSE`，调用方跳过那条断言。
   多显示器下"挪到另一块屏"才成立，单显示器上硬测就是假红。
   上下文用**文件作用域的命名结构体**：/TP 按 C++ 编译，两处各写一个匿名
   struct 是两个不同的类型，转换直接报错。 */
typedef struct { HMONITOR self; POINT* out; BOOL* found; } MonOtherCtx;
static BOOL CALLBACK MonitorOtherProc(HMONITOR hm, HDC dc, LPRECT rc, LPARAM p) {
    (void)dc; (void)rc;
    MonOtherCtx* st = (MonOtherCtx*)p;
    if (st->found && *st->found) return FALSE;      /* 已经找到了 */
    if (hm == st->self) return TRUE;
    MONITORINFO minfo;                               /* 别叫 mi：文件里有同名全局/局部 */
    memset(&minfo, 0, sizeof(minfo));
    minfo.cbSize = sizeof(minfo);
    if (!GetMonitorInfoW(hm, &minfo)) return TRUE;
    st->out->x = minfo.rcWork.left + (minfo.rcWork.right - minfo.rcWork.left) / 2;
    st->out->y = minfo.rcWork.top + (minfo.rcWork.bottom - minfo.rcWork.top) / 2;
    *st->found = TRUE;
    return FALSE;
}
static void EnumMonitorsForOther(HMONITOR self, POINT* out, BOOL* found) {
    out->x = out->y = 0;
    *found = FALSE;
    MonOtherCtx st;
    st.self = self; st.out = out; st.found = found;
    EnumDisplayMonitors(NULL, NULL, MonitorOtherProc, (LPARAM)&st);
}

/* 场景AE 用：回读到的矩形是否等于"按既定规则算出的落点"。
   **期望值调用产品自己的纯函数**（`WinComputePlacement`）而不是硬写"左上角 == 光标"：
   光标贴着工作区下沿时整窗放不下，产品会按规则钳进来（实测：工作区底 706、窗口高 260、
   光标 y=498 → 正确落点 446），那种情况硬断言必然假红。
   也不拿"光标在不在窗口里"当判据 —— 窗口自己缩小后那个仍然成立，测不出区别。 */
static BOOL PlacementMatches(const RECT* work, POINT cursor, RECT got) {
    POINT exp;
    WinComputePlacement(work, cursor,
                        (int)(got.right - got.left), (int)(got.bottom - got.top), &exp);
    return got.left == exp.x && got.top == exp.y;
}

/* 场景AE 用：模拟两类"不老实"的程序（真机上都会遇到）。
   ① g_shrinkOnMove > 0：挪过去之后**自己改尺寸** —— 实测 CLaunch 跨不同缩放比例的
      屏就是这样（保持物理尺寸不变，逻辑尺寸 578x437 → 495x374）。落点改成"左上角
      对齐光标"之后，这**不该**影响落点，这正是改规则的理由。
   ② g_jumpOnMove > 0：挪过去之后**又把自己挪走**（带吸附/跟随鼠标行为的启动器、
      面板类工具）。这种只能靠"回读锚点 + 再发一次"。
   两个计数器各自只触发一次，免得无限递归。 */
static int g_shrinkOnMove = 0;
static int g_jumpOnMove = 0;
/* 窗口收到过多少次"位置变化"通知。C+Q 那条"最大化窗口同屏不还原不挪"的断言
   靠它：只看矩形的话，"还原成小窗口、挪一下、再最大化铺回去"结束时的矩形与
   刚开始时**完全一样** —— 正是用户说的"挪跟没挪一样，只会抖一下"。
   数通知次数才分得清"真没动"与"动了一圈又回到原样"。 */
static int g_posChanged = 0;
static LRESULT CALLBACK MoveProbeProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_WINDOWPOSCHANGED) {
        g_posChanged++;
        if (g_shrinkOnMove > 0) {
            g_shrinkOnMove--;
            SetWindowPos(h, NULL, 0, 0, 360, 260,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        } else if (g_jumpOnMove > 0) {
            RECT r;
            g_jumpOnMove--;
            if (GetWindowRect(h, &r))
                SetWindowPos(h, NULL, (int)r.left + 150, (int)r.top + 120, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    return DefWindowProcW(h, m, w, l);
}

int main(void) {
    /* 本测会四处 SetCursorPos、弹探针窗口、还会把探针最大化：先进沙盒
       （左上角横幅 + 记住光标与前台窗口），跑完或按 Esc 都从同一条路还原。 */
    if (!TstSandboxOpen(L"和弦引擎")) {
        printf("  [SKIP] 测试沙盒横幅建不出来（需交互桌面），跳过\n");
        return 0;
    }

    g_state.paused = FALSE;
    SetWindowsHookExW(WH_KEYBOARD_LL, CapProc, GetModuleHandleW(NULL), 0);
    /* 滚轮注入计数（场景Q/T）：只计数，不做任何决策 */
    SetWindowsHookExW(WH_MOUSE_LL, WheelCapProc, GetModuleHandleW(NULL), 0);

    /* 生产路径里动作由 act.c 的执行线程发送，测试必须起同一个线程，
       否则测的是"同步兜底"分支，覆盖不到真实时序。 */
    ActStart();

    /* hook.c 靠"系统是否也认为该键按着"来区分真按与残留；本测试直接调钩子
       过程，系统并不知道伪造事件，所以换成测试自己的状态表。 */
    g_sysKeyHeld = TestSysHeld;

    /* 键位表必须在引擎工作前装配好。生产路径在 WinMain 里调 KeyMapInit；
       本测试不走 WinMain（main.c 的 WinMain 被改名弃用），所以要显式调 ——
       漏掉它模式表就是空的，Alt/F 一个都不生效（所有修饰场景会全红）。 */
    KeyMapInit();

    WNDCLASSW wc = {0};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"CapsEnhanceTest";
    RegisterClassW(&wc);
    g_mainWnd = CreateWindowW(L"CapsEnhanceTest", L"t",
                              WS_POPUP | WS_OVERLAPPEDWINDOW,
                              CW_USEDEFAULT, CW_USEDEFAULT, 1, 1,
                              NULL, NULL, GetModuleHandleW(NULL), NULL);

    /* ---- 场景A：严格要求顺序 —— J 先按、Alt 后到 = 无增强的一次左键 ----
       这里原先测的是"乱序和弦"：按下触发键后等 50ms 稳定期再开火，好让迟到的
       Alt 也能生效。现已改成**严格要求顺序**（修饰键必须先按住，
       再按触发键）—— 稳定期已删除，按下即开火，反向顺序就是一次普通动作，
       不再补正。这个场景就此反过来：Alt 迟到**不该**改变本次的发送。 */
    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('J', TRUE);  Pump(2);     /* 此刻 Alt 还没按住：本次就是无增强的左键 */
    KeyAlt(VK_LMENU, TRUE); Pump(2);   /* Alt 迟到：不补正 */
    Key('J', FALSE); Pump(2);
    KeyAlt(VK_LMENU, FALSE); Pump(2);
    END_SCENE();
    CHECK(CountVk(VK_LEFT) == 1, "A: 严格要求顺序 C+J+Alt -> 只发 1 次左键（不补正）");

    /* ---- 场景B：F 使 Shift 生效（严格序 C F J） ---- */
    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('F', TRUE); Pump(2);     /* 先按住选区修饰 */
    Key('J', TRUE);  Pump(2);
    Key('J', FALSE); Pump(2);    /* 短点：Shift 生效 */
    Key('F', FALSE); Pump(2);
    END_SCENE();
    CHECK(CountVk(VK_LEFT) == 1 && CountVk(VK_LSHIFT) >= 1,
          "B: C+F+J = Shift+左键 (1次)");

    /* ---- 场景C：F 后到（J 先于 F）-> 本次不带 Shift，不补正 ---- */
    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('J', TRUE);  Pump(2);
    Key('F', TRUE);  Pump(2);    /* F 迟到：不补正 */
    Key('J', FALSE); Pump(2);
    Key('F', FALSE); Pump(2);
    END_SCENE();
    CHECK(CountVk(VK_LEFT) == 1 && CountVk(VK_LSHIFT) == 0,
          "C: 先 J 后 F -> 裸左键 1 次（不补 Shift）");

    /* ---- 场景D：C+J 之后 Alt/F 才到 -> 仍是 1 次裸左键 ---- */
    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('J', TRUE);  Pump(2);
    KeyAlt(VK_LMENU, TRUE); Pump(2);
    Key('F', TRUE);  Pump(2);
    Key('J', FALSE); Pump(2);    /* Alt/F 门闩均生效 -> 不再补齐、也不加 Shift */
    KeyAlt(VK_LMENU, FALSE); Pump(2);
    Key('F', FALSE); Pump(2);
    END_SCENE();
    CHECK(CountVk(VK_LEFT) == 1 && CountVk(VK_LSHIFT) == 0,
          "D: 先 J、后 Alt/F -> 1 次裸左键（序严格要求）");

    /* ---- 场景AB：按下触发键立即开火，不再等 50ms 稳定期 ----
       旧实现：按下后只置 pending，等 CHORD_SETTLE(50ms) 由 WM_TIMER 开火，
       实测"按下 -> 开始执行"57~71ms（"不跟手"就是这个）。
       现在按下即开火。
       断言用主线程状态（g_activeAct/g_btnCount）而不是注入计数：注入事件
       到达本进程的捕获钩子有延迟（实测可达 ~60ms），拿它测"立即"会飘。 */
    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('J', TRUE);
    Sink();                        /* 只把 WM_TRIG_DOWN 派发掉，不做任何等待 */
    CHECK(g_activeAct == ACT_LEFT && g_btnCount == 1,
          "AB: 按下触发键立即开火（无稳定期等待）");
    Key('J', FALSE); Pump(2);
    END_SCENE();

    /* ---- 场景AC：跳词在飞时按下的键不能被丢掉 ----
       一次点按现在是两条请求（按下开火 + 抬起补齐），两者的 act/fillAct 互补。
       ResetEngine 的 ActClearKeepFill 曾经按"fillAct != NONE"判"这条属于本次
       点按"，于是**开火那条**（fillAct 为空）被当成重复尾流丢掉 —— 用户按了键
       却没有输出。改成显式 keep 标志后，开火与补齐都保留。
       这里用慢 NavJump 桩把跳词拉长，让按键请求确实排在跳词后面。 */
    Reset();
    g_slowJumpMs = 400;
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('N', TRUE); Pump(2);        /* 跳词：立即开火，占住执行线程 400ms */
    Pump(60);                       /* 等它确实在跑 */
    Key('J', TRUE); Pump(2);        /* 跳词期间点按：请求排在跳词后面 */
    Key('J', FALSE); Pump(2);
    Key(CLI_CAPS, FALSE);           /* 松 C：ResetEngine（清重复尾流） */
    Pump(600); Drain();
    g_slowJumpMs = 0;
    CHECK(CountVk(VK_LEFT) >= 1, "AC: 跳词期间点按的方向键不被复位清掉");

    /* ---- 场景E：长按 C+J（无 D）连续重复，松手后不再输出 ----
       发送是异步的：读计数前先 Drain，比较点都取在"松手之后"，
       这样断言的是"松手之后不再产生新的输出"，而不是跟异步时序赛跑。 */
    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('J', TRUE); Pump(300);   /* 按下即开火 + 首次150ms重复 + 若干 */
    Drain();
    int duringHold = CountVk(VK_LEFT);
    Key('J', FALSE); Pump(2);    /* 抬手：不应再补(无D) */
    END_SCENE();
    int afterUp = CountVk(VK_LEFT);
    Pump(400); Drain();
    CHECK(duringHold >= 2, "E: 长按 C+J 连续重复");
    CHECK(afterUp - duringHold <= 1, "E: 松手后最多只剩已派发的那一发");
    CHECK(CountVk(VK_LEFT) == afterUp, "E: 松手后不再继续输出左键");

    /* ---- 场景F：单点 C+J 无 D = 1 左键（不补齐） ---- */
    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('J', TRUE);  Pump(2);
    Key('J', FALSE); Pump(2);    /* 按下即开火、抬起只补齐：无增强 -> 1 次 */
    END_SCENE();
    CHECK(CountVk(VK_LEFT) == 1, "F: 单点 C+J = 1 左键");

    /* ---- 场景G：按住 C 时 F 单独按住（不触发任何 trigger）= 0 注入 ---- */
    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('F', TRUE);  Pump(150);
    Key('F', FALSE); Pump(2);
    END_SCENE();
    CHECK(CountVk(VK_LEFT) == 0 && CountVk(VK_LSHIFT) == 0,
          "G: C+F 按住无 trigger = 不注入任何键");

    /* ---- 场景H：按住 C+F 依次点 J、K，两次都应 Shift 位移 ---- */
    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('F', TRUE);  Pump(2);    /* F 一直按住 */
    Key('J', TRUE);  Pump(2);
    Key('J', FALSE); Pump(2);    /* Shift+左 */
    Key('K', TRUE);  Pump(2);
    Key('K', FALSE); Pump(2);    /* Shift+下 */
    Key('F', FALSE); Pump(2);
    END_SCENE();
    CHECK(CountVk(VK_LEFT) == 1 && CountVk(VK_DOWN) == 1 && CountVk(VK_LSHIFT) >= 2,
          "H: C+F 按住点 J/K 均带 Shift");

    /* ---- 场景I：J、K 同时按住（曾导致"一直输出左键"）----
       旧实现钩子只记一个按住的键：J 按住时再按 K 会把 J 顶掉，
       J 的抬起事件再也发不出去，引擎收不到 UP 就永远重复 LEFT。 */
    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('J', TRUE);  Pump(200);      /* 长按 J：重复左键 */
    int leftAtK = CountVk(VK_LEFT);
    Key('K', TRUE);  Pump(200);      /* J 未抬起时按 K：应切到下键 */
    int downAtK = CountVk(VK_DOWN);
    Key('K', FALSE); Pump(120);      /* 松开 K：退回仍按着的 J，继续左键 */
    int leftAfterKUp = CountVk(VK_LEFT);
    Key('J', FALSE); Pump(2);        /* 松开 J：必须停止 */
    Pump(50); Drain();
    int leftFinal = CountVk(VK_LEFT);
    int downFinal = CountVk(VK_DOWN);
    Pump(400); Drain();              /* 再等 400ms：不应再有任何注入 */
    END_SCENE();
    CHECK(downAtK >= 1, "I: J 按住时再按 K -> 切到下键");
    CHECK(leftAfterKUp > leftAtK, "I: 松开 K 后退回仍按着的 J（继续左键）");
    CHECK(CountVk(VK_LEFT) == leftFinal && CountVk(VK_DOWN) == downFinal,
          "I: 全部抬起后重复停止（不再无限输出左键）");

    /* ---- 场景J：左 Alt 是增强键（增益），走系统键消息路径 ---- */
    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    KeyAlt(VK_LMENU, TRUE);  Pump(2);   /* WM_SYSKEYDOWN：门闩 Alt */
    Key('J', TRUE);  Pump(2);
    Key('J', FALSE); Pump(2);           /* 短点：增益补齐到 3 */
    KeyAlt(VK_LMENU, FALSE); Pump(2);
    END_SCENE();
    CHECK(CountVk(VK_LEFT) == 3, "J: 左 Alt 是增强键（Caps+Alt+J = 3 次左键）");
    CHECK(CountVk(VK_LMENU) == 0, "J: Alt 本身不外泄（被屏蔽）");

    /* ---- 场景K：长按 J 中途松开 Caps -> 重复必须立刻停止 ---- */
    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('J', TRUE);  Pump(200);          /* 长按重复左键 */
    Key(CLI_CAPS, FALSE); Pump(2);       /* J 还按着就松开 C：映射失效 */
    Key('J', FALSE); Pump(2);
    Pump(50); Drain();
    int nKStopped = CountVk(VK_LEFT);
    Pump(400); Drain();                  /* 再等 400ms：不应再有注入 */
    CHECK(CountVk(VK_LEFT) == nKStopped, "K: 松开 Caps 后重复立刻停止");

    /* ---- 场景L：清卡键（SendClearStuckModifiers 的判定）----
       卡键 = OS 逻辑按下 && 物理未按（钩子维护的物理表，注入的键不进表）。
       清理分两段：① 注入记账的键无条件补抬；② 全 VK 扫描兜底 —— 与卡键是
       谁造成的无关（别的程序崩溃留下的也清）。protectSeededHolds 控制怎么
       对待"启动播种的按住"（g_phys 三态里的 2）：TRUE 保护（启动语义），
       FALSE 只保护钩子亲眼见过的按住（重启/退出语义）。 */
    Reset();
    SendEvent(VK_LCONTROL, FALSE); Pump(30);     /* 注入 Ctrl down（逻辑按下） */
    CHECK(g_phys[VK_LCONTROL] == 0, "L: 注入的键不进物理表");
    SendClearStuckModifiers(FALSE); Pump(30); Drain();
    CHECK(SeqIdx(VK_LCONTROL, 1) >= 0, "L: 卡住的 Ctrl 被补发抬起");
    SendEvent(VK_LCONTROL, TRUE); Pump(10);      /* 收尾：确保系统状态干净 */
    Pump(30);

    /* 物理按住的键不能被清掉（用户真的按着 Ctrl 时清理应放过它）。
       模拟：注入 down 后手工把"注入过"标记清零、物理表置位，
       相当于"用户物理按住且与我们无关"的状态。 */
    SendEvent(VK_LCONTROL, FALSE); Pump(30);
    /* 直接清 send.c 的注入记账：g_injMask 在同一编译单元 */
    InjNote(VK_LCONTROL, TRUE);
    g_phys[VK_LCONTROL] = 1;                     /* 钩子亲眼见过的物理按住 */
    ResetRec();
    SendClearStuckModifiers(FALSE); Pump(30); Drain();
    CHECK(SeqIdx(VK_LCONTROL, 1) < 0, "L: 物理按住的 Ctrl 不被清理");
    g_phys[VK_LCONTROL] = 0;
    SendEvent(VK_LCONTROL, TRUE); Pump(10);      /* 收尾 */
    Pump(30);

    /* 非修饰键同样要有账可查（方向键残留曾是清理的盲区：按词跳转/逐格补齐
       注入的 ←↓→↑ 被进程死亡截断就是这种状态）。 */
    ResetRec();
    SendEvent(VK_LEFT, FALSE); Pump(30);
    SendClearStuckModifiers(FALSE); Pump(30); Drain();
    CHECK(SeqIdx(VK_LEFT, 1) >= 0, "L: 卡住的方向键（注入残留）被补发抬起");
    SendEvent(VK_LEFT, TRUE); Pump(10);
    Pump(30);

    /* 外来卡键：**不是本程序注入**的（无注入账）、钩子也没见过物理按下 ——
       别的程序注入后崩溃留下的正是这种状态。② 全 VK 扫描必须兜住它：
       重启的"重置键盘"要能清掉不是本程序造成的卡键（KeyCleaner 同效）。 */
    ResetRec();
    SendEvent(VK_LEFT, FALSE); Pump(30);
    InjNote(VK_LEFT, TRUE);                      /* 抹账：装作与我们无关 */
    SendClearStuckModifiers(FALSE); Pump(30); Drain();
    CHECK(SeqIdx(VK_LEFT, 1) >= 0, "L: 外来卡键（无注入账、无物理按下）被全VK扫描清掉");
    SendEvent(VK_LEFT, TRUE); Pump(10);
    Pump(30);

    /* 物理按住的普通键同样受保护（扫全 VK 也不能动用户正按着的键）。 */
    ResetRec();
    SendEvent(VK_LEFT, FALSE); Pump(30);
    InjNote(VK_LEFT, TRUE);
    g_phys[VK_LEFT] = 1;                         /* 钩子亲眼见过的物理按住 */
    SendClearStuckModifiers(FALSE); Pump(30); Drain();
    CHECK(SeqIdx(VK_LEFT, 1) < 0, "L: 物理按住的方向键不被清理");
    g_phys[VK_LEFT] = 0;
    SendEvent(VK_LEFT, TRUE); Pump(10);
    Pump(30);

    /* 播种按住（g_phys==2：启动时就按着、钩子没见过按下）的两种语义：
       启动路径（TRUE）把它当"用户按着"保护 —— 登录时按着 Shift 不该被抖掉；
       重启路径（FALSE）把它清掉 —— 用户显式的"重置键盘"要能清掉上上次
       崩溃留下的修饰键卡键（它与"用户正按着"状态同态，只有这里能区分）。 */
    ResetRec();
    SendEvent(VK_LCONTROL, FALSE); Pump(30);
    InjNote(VK_LCONTROL, TRUE);
    g_phys[VK_LCONTROL] = 2;                     /* 播种按下 */
    SendClearStuckModifiers(TRUE); Pump(30); Drain();
    CHECK(SeqIdx(VK_LCONTROL, 1) < 0, "L: 启动语义下播种按住受保护（不误清用户按着的键）");
    SendClearStuckModifiers(FALSE); Pump(30); Drain();
    CHECK(SeqIdx(VK_LCONTROL, 1) >= 0, "L: 重启语义下播种按住被清掉（清掉别的程序留的卡键）");
    g_phys[VK_LCONTROL] = 0;
    SendEvent(VK_LCONTROL, TRUE); Pump(10);      /* 收尾 */
    Pump(30);

    /* ---- 场景M：原生按词跳转的按键序列（Ctrl 提前抬起 bug 的回归）----
       Ctrl 必须先于方向键按下、后于方向键抬起，否则目标收到的
       只是单格方向键。 */
    Reset();
    SendNativeWordJump(DIR_LEFT, FALSE);
    Drain();   /* 注入事件要泵消息才会被本线程的捕获钩子看到 */
    int cd  = SeqIdx(VK_LCONTROL, 0);
    int ld  = SeqIdx(VK_LEFT, 0);
    int lu  = SeqIdx(VK_LEFT, 1);
    int cu  = SeqIdx(VK_LCONTROL, 1);
    CHECK(cd >= 0 && ld >= 0 && lu >= 0 && cu >= 0,
          "M: Ctrl+方向 四段序列齐全");
    CHECK(cd < ld && ld < lu && lu < cu,
          "M: 顺序正确 Ctrl↓ -> ←↓ -> ←↑ -> Ctrl↑");
    CHECK(CountVk(VK_LCONTROL) == 1, "M: Ctrl 只按一次");

    /* ---- 场景N：按住 C 时鼠标滚轮的决策（三路分流 + 吞格只发生在横向） ----
       Caps + 滚轮            = **快速滚动**（WheelScrollMul 倍）-> WM_WHEEL_ACCEL
       Caps + Alt + 滚轮       = **持续滚动**                   -> WM_WHEEL_ENH
       Caps + Shift + 滚轮     = **横向滚动**                    -> WM_WHEEL_HACCEL
       **吞不吞物理格**：横向吞（物理格是纵向事件，放行就横纵混滚）；
       持续滚动档也吞 —— 那时滚轮是"控制杆"，同向滚的语义只有"提速"，
       不该顺带真滚一格（双重效果）；启动时吞掉不会没反馈，因为通道一激活
       就立刻补发第一格。放大档不吞（它是"加强"：系统一格 + 我们补几格）。
       注：不把生产的 LowLevelMouseProc 真正挂进钩子链 —— 万一哪天
       LLMHF_INJECTED 守卫被删掉，真挂链上会让注入事件自我放大成风暴。
       直接调用它喂"硬件事件"/"注入事件"两条路径，都能确定性地覆盖到。 */
    Reset();
    /* 滚轮发给焦点窗口（Win10+ 悬停时还按光标下窗口）：先把两者收进沙盒，
       后面任何一步真注入的滚轮都不会落到开发者正在用的程序上（见 test_sandbox.h）。 */
    TstSandboxWheelPad();
    int d = 0, mul = 0;

    Key(CLI_CAPS, FALSE); Pump(2);       /* 先确保未按 C 的基线 */
    CHECK(Wheel(120, 0) != 1 && !TakeWheelAccel(NULL, NULL),
          "N: 未按 C -> 不吞、不投递");

    Key(CLI_CAPS, TRUE); Pump(2);
    CHECK(Wheel(120, 0) != 1, "N: 只按 C（快速滚动）-> 物理那一格照常放行");
    CHECK(TakeWheelAccel(&d, &mul) && d == 120 && mul == 3,
          "N: 只按 C -> 投递放大请求（倍数 = WheelScrollMul 缺省 3）");
    CHECK(!TakeWheelAccel(NULL, NULL), "N: 一次滚轮只投递一次请求");

    Wheel(-120, 0);                      /* 方向要带对 */
    CHECK(TakeWheelAccel(&d, &mul) && d == -120 && mul == 3,
          "N: 按住 C 下滚 -> 投递 delta=-120（方向原样带过去）");

    /* 加上增强修饰键 -> 持续滚动（另一条消息） */
    KeyAlt(VK_LMENU, TRUE); Pump(2);
    CHECK(Wheel(120, 0) == 1, "N: C+Alt+滚轮（持续滚动）-> 物理那一格被完全拦截");
    CHECK(TakeWheelEnh(&d) && d == 120, "N: C+Alt+滚轮 -> 投递持续滚动请求");
    CHECK(!TakeWheelAccel(NULL, NULL), "N: 持续滚动时不走放大通道（互斥）");
    KeyAlt(VK_LMENU, FALSE); Pump(2);

    Wheel(120, LLMHF_INJECTED);          /* 我们注入出去的滚轮回到钩子 */
    CHECK(!TakeWheelAccel(NULL, NULL) && !TakeWheelEnh(NULL),
          "N: 注入的滚轮不再投递（防无限放大）");

    g_state.paused = TRUE;               /* 暂停映射：也不接管 */
    CHECK(Wheel(120, 0) != 1 && !TakeWheelAccel(NULL, NULL), "N: 暂停时不吞也不投递");
    g_state.paused = FALSE;

    /* WheelScrollMul < 2 -> 放大关闭：不投递放大请求（物理格本来就没吞） */
    WriteChordIni("[General]\r\nWheelScrollMul = 1\r\n");
    ConfigLoadFrom(L"obj/test/chordtest.ini");
    CHECK(Wheel(120, 0) != 1 && !TakeWheelAccel(NULL, NULL),
          "N: WheelScrollMul=1 -> 不放大（完全按系统原本行为）");
    ConfigLoadFrom(L"obj/test/__absent__.ini");   /* 回缺省（2） */

    Key(CLI_CAPS, FALSE); Pump(2);

    /* ---- 场景P：Caps+Tab 是"单发"翻转 —— 按一次只切一次 ----
       ACT_CAPSLOCK 原来被当作可重复、可补齐的普通动作：长按期间每
       REPEAT_INTERVAL(35ms) 切一次，切换次数取决于按住时长（偶数次 = 没切，
       CapsLock 看上去"没反应"），现象就是"caps+tab 有时要按两下才能取消锁定"。
       现在：只切一次，不进重复节奏、也不做松手补齐。
       注意 VK_CAPITAL 是真实开关键，注入会切换**本机**大小写状态 —— 测完恢复。 */
    int capsWasOn = (GetKeyState(VK_CAPITAL) & 1) ? 1 : 0;

    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key(VK_TAB, TRUE); Pump(250);        /* 远长于首次重复延迟 + 多个重复周期 */
    Key(VK_TAB, FALSE); Pump(2);
    END_SCENE();
    CHECK(CountVk(VK_CAPITAL) == 1, "P: 长按 C+Tab 只切换一次（不重复）");

    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    KeyAlt(VK_LMENU, TRUE); Pump(2);     /* 增益门闩：补齐规则对开关键不适用 */
    Key(VK_TAB, TRUE); Pump(2);
    Key(VK_TAB, FALSE); Pump(2);         /* 短点 */
    KeyAlt(VK_LMENU, FALSE); Pump(2);
    END_SCENE();
    CHECK(CountVk(VK_CAPITAL) == 1, "P: 带增益短点 C+Alt+Tab 也只切一次（不补齐）");

    /* 争议路径：另一个键正在重复时按下 Tab（开关键），只切一次；
       随后松开那个键（引擎的"退回上一个仍按着的键"）不能把它再切一次
       —— 切两次等于又切回去，用户看到的还是"没反应"。 */
    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('J', TRUE); Pump(200);           /* J 进入长按重复 */
    Key(VK_TAB, TRUE); Pump(2);          /* 切换分支：应立即切一次 */
    Drain();
    int capsAfterTab = CountVk(VK_CAPITAL);
    Key('J', FALSE); Pump(2);            /* 松开 J：不应"退回"到 Tab 再切 */
    Drain();
    int capsAfterJUp = CountVk(VK_CAPITAL);
    Key(VK_TAB, FALSE); Pump(2);
    END_SCENE();
    CHECK(capsAfterTab == 1 && capsAfterJUp == 1 && CountVk(VK_CAPITAL) == 1,
          "P: J 重复中按 Tab 只切一次（松手不会退回补切）");

    /* 恢复本机 CapsLock 状态（测试不改用户的键盘状态） */
    if (((GetKeyState(VK_CAPITAL) & 1) ? 1 : 0) != capsWasOn) {
        SendKeyOnce(VK_CAPITAL, FALSE);
        Pump(30); Drain();
    }

    /* ---- 场景Q：滚轮注入跑到专用线程上（不在主线程 Sleep） ----
       注入里带 Sleep（逐格 2ms），主线程一旦不在"等消息"状态，系统对低级钩子的
       事件是**直接跳过**（不是延后补发）——松开 Caps 的 keyup 被漏掉就卡住
       g_cMod，表现是"松开 C 后还在滚 + 之后按 Tab 冒出大写锁定"。
       这里验证经专用线程发出去之后，格数与方向都正确。两轴语义不同：
         · 纵向放大：只补 (mul-1) 格（物理那格由系统照常送达）；
         · 横向滚动：注入**全部** n 格（物理那格已被钩子吞掉）。
       倍数换算单独断言 SendWheelExtraCount（真注入条数不好稳定观测）。
       左右各来一次（净滚动量为 0），避免测试真的把光标下的窗口滚走。 */
    Reset();
    Pump(150); Sink();                   /* 先把残留的请求冲干净 */

    /* 本场景是第一次**真的**注入滚轮：先把焦点/光标收进沙盒，再确认收进来了。 */
    TstSandboxWheelPad();
    {
        DWORD fgPid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &fgPid);
        CHECK(fgPid == GetCurrentProcessId(),
              "沙盒：注入滚轮前焦点已收进本进程窗口（不会滚到别人）");
    }

    CHECK(SendWheelExtraCount(0) == 0 && SendWheelExtraCount(1) == 0,
          "Q: 倍数 0/1 -> 不补格（等同关闭）");
    CHECK(SendWheelExtraCount(2) == 1 && SendWheelExtraCount(3) == 2,
          "Q: 倍数 -> 补 N-1 格");
    CHECK(SendWheelExtraCount(999) == WHEEL_EXTRA_MAX,
          "Q: 倍数超上限 -> 补格数被钳住");

    ResetWheelRec();
    ActWheelPost(120, 2, FALSE);         /* 纵向倍数 2 -> 补 1 格 */
    Pump(100); Drain();
    CHECK(g_wheelInj == 1 && g_wheelSum != 0, "Q: 纵向倍数 2 -> 补 1 格");
    CHECK(g_whInj == 0, "Q: 纵向不会误发到横轴");

    ResetWheelRec();
    ActWheelPost(-120, 3, FALSE);        /* 方向原样带过去 */
    Pump(100); Drain();
    CHECK(g_wheelInj == 2 && g_wheelSum < 0, "Q: 倍数 3 -> 补 2 格、方向为负");

    ResetWheelRec();
    ActWheelPost(120, 1, FALSE);         /* 倍数 1 = 不放大 -> 一格都不补 */
    Pump(100); Drain();
    CHECK(g_wheelInj == 0, "Q: 倍数 1 -> 一格都不补（物理格交给系统）");

    /* full=TRUE：物理格已被钩子吞掉（正按着 Hyper 键时），所以**整量**注入。
       这条与上面那条只差一个标志，但差了整整一格 —— 混起来就是"有时候
       少滚一格"。 */
    ResetWheelRec();
    ActWheelPost(120, 2, TRUE);
    Pump(100); Drain();
    CHECK(g_wheelInj == 2 && g_wheelSum > 0, "Q: full -> 倍数 2 整量注入 2 格（物理格已被吞）");

    ResetWheelRec();
    ActWheelPost(120, 1, TRUE);
    Pump(100); Drain();
    CHECK(g_wheelInj == 1, "Q: full 且倍数 1 -> 仍要注入 1 格（物理格已被吞）");

    ResetWheelRec();
    ActWheelPostH(120, 1);               /* 横向倍数 1 -> 注入 1 格 */
    Pump(100); Drain();
    CHECK(g_whInj == 1 && g_whSum != 0, "Q: 横向倍数 1 -> 注入 1 格");

    ResetWheelRec();
    ActWheelPostH(120, 3);               /* 横向倍数 3 -> 注入 3 格 */
    Pump(100); Drain();
    CHECK(g_whInj == 3, "Q: 横向倍数 3 -> 注入 3 格");
    CHECK(g_wheelInj == 0, "Q: 横向不会误发到纵轴");

    ResetWheelRec();
    ActWheelPostH(-120, 2);              /* 方向原样带过去 */
    Pump(100); Drain();
    CHECK(g_whInj == 2, "Q: 横向反向同样注入 2 格");

    ResetWheelRec();
    ActWheelPostH(120, 0);               /* 无效参数 */
    ActWheelPostH(0, 3);
    Pump(100); Drain();
    CHECK(g_whInj == 0, "Q: 倍数 0 或 delta=0 -> 一格都不注入");

    /* ---- 场景Q2：滚轮注入的两个"慢"与"丢"（真机实测） ----
       ① 格间间隔的精度：进程没提高定时器精度时，Sleep 的最小粒度是**一个系统
          tick** —— Sleep(2) 实测单次 15.6ms，于是"补 3 格"要 30.5ms 而不是
          设计的 4ms，注入线程比滚轮送格还慢，队列一路积压（实测排队 203ms）。
          已改用高精度可等待定时器（send.c 的 WaitMs），实测降到 ~9ms。
          断言用**5 次取最小**：最小值对机器负载最不敏感，而一旦退回 Sleep，
          它会整片抬到 31ms，必然越界。
       ② 松手只丢陈旧项：原来 ResetEngine 整队清空，把每次甩轮尾部还没补发的
          2~4 条一起吞掉（实测 68 格入队、只注入 42 次）—— 那正是"有时候不
          加速、松开重按才行"的成因。判据 WheelStale 是纯函数，这里直接断言
          它的边界；队列遍历本身只有两行，不值得为它伪造时钟。 */
    {
        /* 直接量"格间等待"本身，**不经过 SendInput**：在钩子所属线程上同步注入
           会撞上"注入事件要由本线程的钩子处理、而本线程正卡在 SendInput 里"，
           耗时变成 ~300ms 的钩子超时（实测这么飘过 311ms），测的就不是间隔了。
           生产路径不会这样（注入在 act.c 的专用线程上），所以只量 WaitMs。 */
        LARGE_INTEGER f, a, b;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&a);
        for (int k = 0; k < 10; k++) WaitMs(WHEEL_GAP_MS);
        QueryPerformanceCounter(&b);
        double per = (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart / 10.0;
        CHECK(per < 8.0,
              "Q2: 格间等待 ≈2ms（不是一个 15.6ms 的系统 tick；退回 Sleep 会是 15.6）");
        printf("        (WHEEL_GAP_MS=%d 实测单次 %.1f ms)\n", WHEEL_GAP_MS, per);

        ULONGLONG now = GetTickCount64();
        CHECK(WheelStale(now - 200, now, ACT_WHEEL_STALE_MS),
              "Q2: 200ms 前入队的请求算陈旧（松手会丢）");
        CHECK(!WheelStale(now, now, ACT_WHEEL_STALE_MS),
              "Q2: 刚入队的请求不算陈旧（松手必须留下并补发）");
        CHECK(WheelStale(now, now, 0), "Q2: 阈值 ms<=0 = 整队清空");
    }

    /* ---- 场景O：超限"改道"的落点校验契约 ----
       背景（QQ 实测）：MaxArrowSteps 超限后 SendArrows 改发原生 Ctrl+方向，
       但改道的落点由**目标程序自己的词切分**决定 —— QQ/Chromium 按 ICU
       词典切、1~2 字一步，我们按"连续汉字段"整段算（一次 10 字），两者不一致
       时改道会把光标丢在整段中间（日志实例：期望 82，改道后停在 92，再按一次
       停在 90）。修法：SendArrows 把"本次是改道"返回给调用方，nav.c 对改道这
       一次也回读落点并按差额补足；补正自己走 SendArrowsStrict，绝不再改道。
       真实落点要有真编辑器才能验；这里验的是发送层契约（可确定性断言）：
       哪种情形返回哪个模式、注入的键序列对不对。 */
    WriteChordIni("[General]\r\nMaxArrowSteps = 3\r\nOverStepMode = 1\r\n");
    ConfigLoadFrom(L"obj/test/chordtest.ini");

    ResetRec();
    int mode = SendArrows(DIR_LEFT, 5, FALSE);     /* 5 >= 3：超限 */
    Pump(30);
    CHECK(mode == ARROW_SEND_HANDOFF, "O: 超限+OverStepMode=1 -> 返回\"已改道\"");
    CHECK(CountVk(VK_LCONTROL) == 1 && CountVk(VK_LEFT) == 1 && CountVk(VK_RIGHT) == 0,
          "O: 改道发的是 Ctrl+方向（一支，不逐格）");
    CHECK(SeqIdx(VK_LCONTROL, 0) < SeqIdx(VK_LEFT, 0)
          && SeqIdx(VK_LEFT, 1) < SeqIdx(VK_LCONTROL, 1),
          "O: Ctrl 先按后抬（夹住方向键）");

    ResetRec();
    mode = SendArrows(DIR_LEFT, 2, FALSE);         /* 2 < 3：不超限 */
    Pump(30);
    CHECK(mode == ARROW_SEND_STEPS && CountVk(VK_LEFT) == 2 && CountVk(VK_LCONTROL) == 0,
          "O: 未超限 -> 逐格 2 步、不带 Ctrl");

    ResetRec();
    SendArrowsStrict(DIR_LEFT, 5, FALSE);          /* 补正：即使超限也必须逐格 */
    Pump(30);
    CHECK(CountVk(VK_LEFT) == 5 && CountVk(VK_LCONTROL) == 0,
          "O: 补正路径不因超限再改道（逐格 5 步、无 Ctrl）");

    WriteChordIni("[General]\r\nMaxArrowSteps = 3\r\nOverStepMode = 0\r\n");
    ConfigLoadFrom(L"obj/test/chordtest.ini");
    ResetRec();
    mode = SendArrows(DIR_LEFT, 5, FALSE);
    Pump(30);
    CHECK(mode == ARROW_SEND_ONE && CountVk(VK_LEFT) == 1 && CountVk(VK_LCONTROL) == 0,
          "O: OverStepMode=0 -> 只发一格，返回\"不补正\"");

    /* 复位成缺省：本场景是最后一个，但别给以后新加的场景留坑
       （SendArrows 的行为受 MaxArrowSteps/OverStepMode 影响） */
    ConfigLoadFrom(L"obj/test/__absent__.ini");         /* 文件不存在 -> 全部回缺省 */

    /* ---- 场景R：Caps+增强修饰+滚轮 = 持续滚动 ----
       "滚一下就一直滚、继续同向滚提速、反向滚/松开修饰/松开 C 立即停"，
       速度两端 = AutoScrollInterval（起步）/ AutoScrollFastMs（上限），
       **各自独立配置**（不再跟倍数项 WheelScrollMul 共用任何值）。
       状态机（active/dir/gear）由主线程在锁内维护，可确定性断言；
       "真的在注入"由滚轮计数钩子观测（方向要与 dir 一致）。
       计数钩子只数**我们注入的**滚轮（LLMHF_INJECTED），与场景Q/T 共用，
       所以每段观测前先 ResetWheelRec。 */
    Reset();
    int base = CfgInt(CFG_AUTOSCROLL_INTERVAL);     /* 最慢档 = 1500 */
    int fast = CfgInt(CFG_AUTOSCROLL_FAST_MS);        /* 最快档 = 60（独立配置项） */
    CHECK(fast == 60, "R: 最快档 = AutoScrollFastMs 缺省 60ms/格");
    CHECK(CfgInt(CFG_WHEEL_SCROLL_MUL) == 3,
          "R: 倍数项与水平无关（WheelScrollMul 仍是 3，两边各自独立）");
    CHECK(ActAutoScrollTick() == 0, "R: 未启动时速度为 0");
    CHECK(!ActAutoScrollActive(), "R: 初始未在连续滚动");

    Key(CLI_CAPS, TRUE); Pump(2);
    KeyAlt(VK_LMENU, TRUE); Pump(2);              /* 默认增强键：左 Alt */
    CHECK(ModeDown(MODE_ENHANCE), "R: 按住 Alt -> 增强模式生效");

    CHECK(base == 1500, "R: 初始速度缺省 1500ms/格（约 2 格/秒）");
    CHECK(fast < base, "R: 最快档的毫秒数必须比初始档小（= 更快，阶梯方向正确）");
    CHECK(!ActAutoScrollNoSmooth(), "R: 平滑注入缺省开启（未命中 NoSmoothScroll 名单）");

    /* 持续滚动会由工作线程**真的**注入滚轮：焦点/光标先收进沙盒。 */
    TstSandboxWheelPad();
    ActAutoScrollWheel(120);               /* 第一滚：增强档、最慢档、向上 */
    CHECK(ActAutoScrollActive() &&
          ActAutoScrollDir() == 1 && ActAutoScrollGear() == 1,
          "R: 从最慢档启动（档 1 / 向上）");
    CHECK(ActAutoScrollTick() == base, "R: 第 1 档速度 = AutoScrollInterval");

    /* 平滑注入：把一格拆成小数刻度、发得更密，但**速度不变**。
       最慢档 1500ms/格 -> delta = round(120*40/1500) = 3（仍是小数刻度）。 */
    CHECK(ActAutoScrollDelta() == 3,
          "R: 最慢档拆成小数刻度（delta=round(120*40/1500)=3，仍是一格的零头）");
    CHECK(ActAutoScrollBeat() < ActAutoScrollTick(),
          "R: 平滑模式节拍更短（注入更密）");
    {
        /* 速度等价：delta/beat 应等于 120/每格时长。delta 是整数刻度，必然
           有四舍五入，容差取半个节拍（|d - x| <= 0.5  =>  |d*tick - 120*beat| <= tick/2）。 */
        int lhs = ActAutoScrollDelta() * ActAutoScrollTick();
        int rhs = WHEEL_STD_DELTA * ActAutoScrollBeat();
        int tol = ActAutoScrollTick() / 2 + 1;
        CHECK(lhs >= rhs - tol && lhs <= rhs + tol,
              "R: 平滑前后速度等价（与整格模式一致，仅整数刻度舍入误差）");
    }

    /* 逐档提速：中间档不止两档，速度单调变快（每格时长单调变短）。
       注意从"最慢"到"最快"是变快，所以节拍（ms/格）应当**变短**。 */
    int t1 = ActAutoScrollTick();
    ActAutoScrollWheel(120);
    int t2 = ActAutoScrollTick();
    int g2 = ActAutoScrollGear();
    CHECK(g2 == 2 && t2 != t1, "R: 同向再滚 -> 进第 2 档（速度变化）");
    ActAutoScrollWheel(120);
    int t3 = ActAutoScrollTick();
    CHECK(ActAutoScrollGear() == 3 && t3 != t2, "R: 再滚 -> 第 3 档（中间档不止两档）");
    CHECK(t3 < t1, "R: 档位越高节拍越短（越快）");

    /* 到顶：速度恰好等于 WheelScrollMs，**不会超过**（配置上限） */
    for (int i = 0; i < 10; i++) ActAutoScrollWheel(120);
    int tTop = ActAutoScrollTick(), gTop = ActAutoScrollGear();
    ActAutoScrollWheel(120);
    CHECK(ActAutoScrollGear() == gTop && ActAutoScrollTick() == tTop,
          "R: 到顶档后不再提速（档位饱和）");
    CHECK(tTop == fast, "R: 顶档速度 == AutoScrollFastMs = 60ms/格");
    CHECK(tTop <= base, "R: 最快档不会比初始档还慢（阶梯方向正确）");
    CHECK(ActAutoScrollDelta() > 0 && ActAutoScrollDelta() < 120,
          "R: 顶档仍是小数刻度（平滑提速靠加 delta，不是加格数）");

    /* 命中 [NoSmoothScroll] -> 只发整格：delta 恒为 120、节拍就是速度档。
       这是"某些程序不累积小数刻度（滚了不动）"的兜底，判据是**名单**而不是
       全局开关，所以 ActAutoScrollSetNoSmooth 就是它的可观测入口。 */
    ActAutoScrollSetNoSmooth(TRUE);
    CHECK(ActAutoScrollNoSmooth(), "R: 名单命中 -> 整格模式生效");
    CHECK(ActAutoScrollDelta() == WHEEL_STD_DELTA,
          "R: 整格模式每拍发整格 120（兼容不累积小数刻度的程序）");
    CHECK(ActAutoScrollBeat() == ActAutoScrollTick(),
          "R: 整格模式节拍 = 速度档");
    ActAutoScrollSetNoSmooth(FALSE);
    CHECK(!ActAutoScrollNoSmooth() && ActAutoScrollDelta() < WHEEL_STD_DELTA,
          "R: 关掉后平滑重新开启（delta 回到不足一格）");

    ResetWheelRec();
    /* 上限 2s 且**条件成立就退出**：注入跑在持续滚动通道自己的线程上，负载高的
       CI 机器上几百毫秒还没轮到它是常态 —— 原来固定等 300ms 在 CI 上真红过一次。
       正常机器仍是几十毫秒（第一拍启动时立刻发）。 */
    for (int i = 0; i < 40 && !(g_wheelInj >= 1 && g_wheelSum > 0); i++) Pump(50);
    CHECK(g_wheelInj >= 1 && g_wheelSum > 0, "R: 连续滚动确实在持续注入上滚");
    CHECK(ActAutoScrollDelta() > 0 && ActAutoScrollDelta() < 120,
          "R: 顶档也是小数刻度（平滑提速靠加 delta，不是加格数）");
    CHECK(ActAutoScrollBeat() < ActAutoScrollTick(),
          "R: 平滑节拍仍短于每格时长（细水长流而非一次一大格）");

    ActAutoScrollWheel(-120);              /* 反向：立即终止 + 清零速度 */
    CHECK(!ActAutoScrollActive() && ActAutoScrollDir() == 0 && ActAutoScrollGear() == 0,
          "R: 反向滚动 -> 立即终止并清零档位");

    /* 反向打断后再滚：必须从**最慢档**重来，不残留打断前的速度 */
    ActAutoScrollWheel(120);
    CHECK(ActAutoScrollActive() && ActAutoScrollGear() == 1 && ActAutoScrollTick() == base,
          "R: 反向打断后重置速度 -> 再滚从第 1 档（最慢）重来");
    ActAutoScrollWheel(-120);              /* 收起，免得影响后面的用例 */

    ResetWheelRec();
    ActAutoScrollWheel(-120);              /* 下滚启动（方向 -1） */
    CHECK(ActAutoScrollActive() && ActAutoScrollDir() == -1, "R: 下滚启动（方向 -1）");
    CHECK(ActAutoScrollDelta() < 0, "R: 下滚时 delta 为负（带方向）");
    /* 同上的上限 2s + 条件退出：这条断言只问"方向对不对"，不该由调度延迟决定成败 */
    for (int i = 0; i < 40 && g_wheelSum >= 0; i++) Pump(50);
    CHECK(g_wheelSum < 0, "R: 下滚方向正确（与上方上滚大致抵消）");

    /* ---- 终止规则（2026-09-11 改版）：**松手不再打断** ----
       设计意图是"滚一下就能松手读，想停的时候按一下键"，于是：
         松开 Alt、松开 Caps -> 继续滚；
         按任意键 / 鼠标按键按下 / 不带和弦的滚轮 -> 终止；
         Caps+Alt（增强修饰）+滚轮 -> 那是控制杆（调速），**不**终止；
         超过上限 -> 自行终止（避免"人走开了还在滚"）。 */
    KeyAlt(VK_LMENU, FALSE); Pump(2); Sink();
    CHECK(ActAutoScrollActive(), "R: 松开 Alt -> 继续滚动（不再终止）");

    /* 但"按任意键"包括我们自己的激活键：重新按下 Alt 就是一次真实按键 -> 终止 */
    KeyAlt(VK_LMENU, TRUE); Pump(2); Sink();
    CHECK(!ActAutoScrollActive(), "R: 重新按下 Alt（也算任意键）-> 终止");

    /* 再启动一次，验证"松开 Caps"同样不终止 */
    ActAutoScrollWheel(120);
    CHECK(ActAutoScrollActive(), "R: 重新启动成功");
    Key(CLI_CAPS, FALSE); Pump(2); Sink();
    CHECK(ActAutoScrollActive(), "R: 松开 Caps -> 继续滚动（不再终止）");

    /* 按任意键（普通字母）-> 终止 */
    Key('A', TRUE); Pump(2); Sink();
    CHECK(!ActAutoScrollActive(), "R: 按任意键 -> 终止连续滚动");
    Key('A', FALSE); Pump(2);

    /* 鼠标按键按下 -> 终止 */
    Key(CLI_CAPS, TRUE); Pump(2); KeyAlt(VK_LMENU, TRUE); Pump(2);
    ActAutoScrollWheel(120);
    Sink();
    CHECK(ActAutoScrollActive(), "R: 鼠标场景已重新启动");
    /* "鼠标按下"的样本点取**任务栏**：它在默认拖动黑名单里（不接管），所以这条
       用例只验"鼠标按下打断持续滚动"本身 —— 不会顺带启动一次拖拽，也不受
       桌面上恰好压着哪个窗口的影响（(0,0) 处有什么是随环境变的）。 */
    HWND trayWnd = FindWindowW(L"Shell_TrayWnd", NULL);
    RECT trayRc = { 0, 0, 0, 0 };
    if (trayWnd) GetWindowRect(trayWnd, &trayRc);
    POINT tbPt = { (trayRc.left + trayRc.right) / 2, (trayRc.top + trayRc.bottom) / 2 };
    MousePt(WM_LBUTTONDOWN, tbPt);
    CHECK(!ActAutoScrollActive(), "R: 鼠标按键按下 -> 终止连续滚动");
    MousePt(WM_LBUTTONUP, tbPt);

    /* 鼠标移动 -> **不**终止（移动不是"按键"，否则手一抖就停） */
    ActAutoScrollWheel(120);
    CHECK(ActAutoScrollActive(), "R: 移动场景已启动");
    MouseEv(WM_MOUSEMOVE, 0);
    CHECK(ActAutoScrollActive(), "R: 鼠标移动 -> 不终止");

    /* 带着和弦（Caps+Alt）的滚轮 = 控制杆，只调速、不终止 */
    CHECK(Wheel(120, 0) == 1, "R: 控制杆那一格仍被吞掉（滚轮是控制杆）");
    Sink();                                    /* 让 WM_WHEEL_ENH 走完（同向 -> 进档） */
    CHECK(ActAutoScrollActive(), "R: Caps+Alt+滚轮（控制杆）-> 不终止（只调速）");

    /* 不带和弦的普通滚轮 -> 终止（"没按住时直接打断"） */
    Key(CLI_CAPS, FALSE); Pump(2); KeyAlt(VK_LMENU, FALSE); Pump(2); Sink();
    CHECK(ActAutoScrollActive(), "R: 松手后仍在滚");
    CHECK(Wheel(120, 0) == 0, "R: 不带和弦的滚轮 -> 放行（只剩持续滚动还在跑）");
    CHECK(!ActAutoScrollActive(), "R: 不带和弦的滚轮 -> 终止连续滚动");

    /* ---- 第二版（2026-09-11）补充："滚一下就停"的两个来源 ----
       ① **横向轴**：触控板双指滑动会同时报纵/横两个轴，倾斜滚轮也报横轴。
          它们过去不在控制杆分支里，一路落到"新输入 -> 打断"，于是刚启动的
          持续滚动被同一只手当场掐掉；
       ② **系统自动重复**：被按住的键（含修饰键）会持续发 keydown，把它当成
          "新输入"就等于"滚一格就被自己按住的那个键打断"。
       下面两组都覆盖：和弦按着 -> 整只手势都不打断；真的新按下 -> 打断。 */
    ActAutoScrollWheel(120);
    CHECK(ActAutoScrollActive(), "R: 无和弦状态下重新启动");
    CHECK(WheelH(120, 0) == 0, "R: 不带和弦的横轴滚轮 -> 放行");
    CHECK(!ActAutoScrollActive(), "R: 不带和弦的横轴滚轮 -> 打断（横向也是新输入）");

    Key(CLI_CAPS, TRUE); Pump(2); KeyAlt(VK_LMENU, TRUE); Pump(2); Sink();
    ActAutoScrollWheel(120);
    CHECK(ActAutoScrollActive(), "R: 和弦按上并启动");
    CHECK(WheelH(30, 0) == 1, "R: 和弦按着时的横轴滚轮也被吞掉（同一个手势）");
    CHECK(ActAutoScrollActive(), "R: 和弦按着时的横轴滚轮 -> 不打断");
    CHECK(Wheel(0, 0) == 1, "R: delta=0 的滚轮（占位帧）被吞掉");
    CHECK(ActAutoScrollActive(),
          "R: delta=0 的滚轮 -> 不打断（不带输入信息，不该把滚动停掉）");

    /* 先按住一个普通键（**新按下**算新输入 -> 中断），再启动；之后同一个键的
       keydown 都是系统自动重复（没有抬起），必须**不**打断。 */
    Key('Q', TRUE); Pump(2); Sink();
    CHECK(!ActAutoScrollActive(), "R: 新按下一个键 -> 打断（原语义不变）");
    ActAutoScrollWheel(120);
    CHECK(ActAutoScrollActive(), "R: 键还按着时也能启动持续滚动");
    Key('Q', TRUE); Pump(2); Sink();              /* 自动重复：中间没有抬起 */
    CHECK(ActAutoScrollActive(), "R: 系统自动重复 -> 不打断（重复不是新输入）");
    Key('Q', FALSE); Pump(2); Sink();
    Key('Q', TRUE); Pump(2); Sink();              /* 抬起后再按下 = 真的新输入 */
    CHECK(!ActAutoScrollActive(), "R: 抬起后再按下 -> 打断");
    Key('Q', FALSE); Pump(2); Sink();

    /* ---- 日志契约：诊断日志**只在 C+` 记录模式下生成** ----
       持续滚动的终止原因也走这条约定（它是查"滚一下就停"的唯一现场，但一样
       不该在没开记录时写文件）。判据用文件大小：不开记录 -> 一个字节都不动。
       正向（开了记录确实写得进）由 logsmoke 与其它记录模式用例覆盖，
       这里只钉死"没开就不许写"。 */
    {
        LONGLONG before = LogSize();
        g_recording.store(false);
        ActAutoScrollWheel(120);
        ActAutoScrollInterrupt("测试_未开记录", 0);
        CHECK(LogSize() == before,
              "R: 未开记录 -> 终止不写日志（日志只在记录模式生成）");
    }

    /* 超时 -> 自行终止。这里把上限缩短到 250ms，免得真等 10 分钟；
       注意要**先设上限再启动**，因为超时时刻是在启动/调速时算出来的。 */
    ActAutoScrollTestSetMax(250);
    Key(CLI_CAPS, TRUE); Pump(2); KeyAlt(VK_LMENU, TRUE); Pump(2); Sink();
    ActAutoScrollWheel(120);
    CHECK(ActAutoScrollActive() && ActAutoScrollRemainMs() > 0,
          "R: 超时场景已启动（剩余时间 > 0）");
    Pump(700);                                 /* 泵消息：让工作线程自己走到超时 */
    CHECK(!ActAutoScrollActive(), "R: 超过上限 -> 自动终止（不会永远滚）");
    CHECK(ActAutoScrollRemainMs() == 0, "R: 终止后剩余超时为 0");
    ActAutoScrollTestSetMax(0);                /* 回缺省 10 分钟 */
    Key(CLI_CAPS, FALSE); Pump(2); KeyAlt(VK_LMENU, FALSE); Pump(2); Sink();

    /* 暂停映射 -> 必须停掉持续滚动。
       暂停期间钩子整段被跳过（连"按任意键打断"都收不到），所以这是一条
       **只能靠显式调用**兜住的生命周期路径：漏了它就是"往别的程序里一直滚、
       谁也停不下来"。这里直接调菜单那条路径（ApplyPauseState）。 */
    ActAutoScrollTestSetMax(0);
    ActAutoScrollWheel(120);
    CHECK(ActAutoScrollActive(), "R: 暂停前已启动持续滚动");
    ApplyPauseState();                             /* 托盘"暂停映射" */
    CHECK(!ActAutoScrollActive(), "R: 暂停映射 -> 终止连续滚动");
    ApplyPauseState();                             /* 恢复映射 */
    CHECK(!g_state.paused && !ActAutoScrollActive(), "R: 恢复映射后仍不在滚动");

    /* 两端配成相等 -> 阶梯退化为恒定速度（而不是出错或反向提速） */
    WriteChordIni("[General]\r\nAutoScrollInterval = 1000\r\n"
                  "AutoScrollFastMs = 1000\r\n");
    ConfigLoadFrom(L"obj/test/chordtest.ini");
    ActAutoScrollWheel(120);
    CHECK(ActAutoScrollTick() == 1000, "R: 两端配成相等 -> 速度恒定 1000ms/格");

    /* 端到端：钩子路由与吞格（横向 / 持续滚动都吞，只有放大档放行） */
    ConfigLoadFrom(L"obj/test/__absent__.ini");        /* 回缺省 */
    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    KeyAlt(VK_LMENU, TRUE); Pump(2);
    Sink();                                       /* 冲掉可能残留的消息 */
    ResetWheelRec();
    CHECK(Wheel(120, 0) == 1, "R: 持续滚动档 -> 物理格被完全拦截（滚轮是控制杆）");
    Pump(300);                                    /* 泵消息：驱动状态机并注入 */
    CHECK(ActAutoScrollActive() && ActAutoScrollDir() == 1 && g_wheelInj >= 1,
          "R: 经钩子路由 -> 启动持续滚动");
    END_SCENE();
    ConfigLoadFrom(L"obj/test/__absent__.ini");

    /* ---- 场景T：Caps+Shift+滚轮 = 横向滚动 ----
       只需真实 Shift（与 keymap 的"选区模式 F"无关）；速度 WheelHScrollMul 默认 1。
       轴向优先级高于纵向两路：Shift 排最前。
       方向照抄系统约定：滚轮**向上 = 向左**（浏览器 / 资源管理器 / 表格都是这个
       方向，Firefox 官方快捷键表就写着 Shift+上滚 = 向左）。 */
    Reset();
    /* 下面的横向滚动会真的注入滚轮：焦点/光标先收进沙盒。 */
    TstSandboxWheelPad();
    CHECK(CfgInt(CFG_WHEEL_HSCROLL_MUL) == 1, "T: WheelHScrollMul 缺省为 1（一滚一格）");

    Key(CLI_CAPS, TRUE); Pump(2);
    Key(VK_LSHIFT, TRUE); Pump(2);                /* 真实左 Shift */
    Sink();

    int hd = 0, hm = 0;
    LRESULT consumed = Wheel(120, 0);
    CHECK(consumed == 1, "T: Caps+Shift+滚轮 -> 钩子吞掉物理这一格（防横纵混滚）");
    CHECK(TakeWheelHAccel(&hd, &hm), "T: 投递横向滚动请求");
    CHECK(hd == 120 && hm == 1, "T: 请求带原始方向与倍数 1");
    CHECK(!TakeWheelAccel(NULL, NULL), "T: 不走纵向放大通道（轴向互斥）");
    CHECK(!TakeWheelEnh(NULL), "T: 也不启动持续滚动（按的是 Shift）");
    CHECK(!ActAutoScrollActive(), "T: 确实没有启动持续滚动");

    /* 方向：滚轮向上(delta>0) = 向左(负) —— 与系统 Shift+滚轮一致 */
    ResetWheelRec();
    ActWheelPostH(120, 1);
    Pump(100); Drain();
    CHECK(g_whSum < 0, "T: 滚轮向上 -> 向左（负 delta，同浏览器 Shift+上滚）");
    ResetWheelRec();
    ActWheelPostH(-120, 1);
    Pump(100); Drain();
    CHECK(g_whSum > 0, "T: 滚轮向下 -> 向右（正 delta）");

    /* 倍数可配：3 -> 钩子仍然只投递一条请求（由工作线程注入 3 格） */
    WriteChordIni("[General]\r\nWheelHScrollMul = 3\r\n");
    ConfigLoadFrom(L"obj/test/chordtest.ini");
    Sink();
    int hd3 = 0, hm3 = 0;
    CHECK(Wheel(120, 0) == 1 && TakeWheelHAccel(&hd3, &hm3) && hm3 == 3,
          "T: WheelHScrollMul=3 -> 请求倍数 3");
    ResetWheelRec();
    ActWheelPostH(120, 3);
    Pump(100); Drain();
    CHECK(g_whInj == 3 && g_whSum < 0, "T: 倍数 3 -> 注入 3 格、方向仍向左");
    ConfigLoadFrom(L"obj/test/__absent__.ini");        /* 回缺省（1） */

    /* 关闭（0）：不吞这一格，退回纵向语义 */
    WriteChordIni("[General]\r\nWheelHScrollMul = 0\r\n");
    ConfigLoadFrom(L"obj/test/chordtest.ini");
    Key(VK_LSHIFT, FALSE); Pump(2); Sink();
    Key(VK_LSHIFT, TRUE);  Pump(2); Sink();
    ResetWheelRec();
    CHECK(Wheel(120, 0) != 1, "T: WheelHScrollMul=0 -> 改由纵向接管（放大档，不吞物理格）");
    CHECK(!TakeWheelHAccel(NULL, NULL), "T: 关闭时不再投递横向请求");
    CHECK(TakeWheelAccel(NULL, NULL), "T: 关闭横向后退回纵向放大");
    ConfigLoadFrom(L"obj/test/__absent__.ini");

    /* 松开 Shift 就回到纵向；Caps+Shift 之外不受影响 */
    Key(VK_LSHIFT, FALSE); Pump(2); Sink();
    CHECK(Wheel(120, 0) != 1, "T: 松开 Shift 后退回纵向放大（不吞物理格）");
    int dS = 0, mS = 0;
    CHECK(TakeWheelAccel(&dS, &mS) && mS == 3, "T: 松开 Shift -> 纵向放大（缺省 3 倍）");
    CHECK(!TakeWheelHAccel(NULL, NULL), "T: 松开 Shift 后不再横向");

    /* 真 Shift 的按住状态必须被正确清掉（否则会粘住） */
    CHECK(!g_shiftMod, "T: 松开 Shift 后 g_shiftMod 归 FALSE");
    ModHoldReset();                               /* 暂停/重启路径 */
    CHECK(!g_shiftMod && !g_cMod, "T: ModHoldReset 清掉按住状态");

    Key(CLI_CAPS, TRUE); Pump(2);                 /* 用 Ctrl 也一样不该横向 */
    Key(VK_LCONTROL, TRUE); Pump(2); Sink();
    CHECK(Wheel(120, 0) != 1 && TakeWheelAccel(NULL, NULL),
          "T: Caps+Ctrl+滚轮 仍是纵向（只有 Shift 决定轴向）");
    CHECK(!TakeWheelHAccel(NULL, NULL), "T: Caps+Ctrl+滚轮 不横向");
    Key(VK_LCONTROL, FALSE); Pump(2);
    END_SCENE();

    /* ---- 场景S：EnhanceKeys / ShiftKeys 已**不再读配置** ----
       "配置项中，去掉 EnhanceKeys 与 ShiftKeys，没必要读取配置"
       —— 激活键改成编译期常量（cap.h 的 MODE_*_KEYS_DEFAULT）：配置文件里
       即使写了这两项也一律忽略（解析器不认这两个键名，KeyMapInit 也不读）。
       这么做之所以安全，是因为"模式"这层抽象还在 —— 引擎只问"增强模式生效
       吗"，从不判断按的是哪个键；以后真要改/删激活键，只改常量一处即可。 */
    WriteChordIni("[General]\r\nEnhanceKeys = X\r\nShiftKeys = Y\r\n");
    ConfigLoadFrom(L"obj/test/chordtest.ini");
    KeyMapInit();
    CHECK(ModeFindByVk(VK_LMENU) == MODE_ENHANCE,
          "S: 配置里的 EnhanceKeys 被忽略 —— 增强键仍是固定的 Alt");
    CHECK(ModeFindByVk('D') == -1,
          "S: D 已不是增强键（ModeFindByVk 查不到）");
    CHECK(ModeFindByVk('F') == MODE_SHIFT, "S: 选区键仍是固定的 F");
    CHECK(ModeFindByVk('X') == -1 && ModeFindByVk('Y') == -1,
          "S: 配置里写的 X / Y 不会变成激活键");

    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    KeyAlt(VK_LMENU, TRUE); Pump(2);              /* 固定的增强键：Alt */
    Key('J', TRUE);  Pump(2);
    Key('J', FALSE); Pump(2);                     /* 短点：增强模式 -> 补齐到 3 次 */
    KeyAlt(VK_LMENU, FALSE); Pump(2);
    END_SCENE();
    CHECK(CountVk(VK_LEFT) == 3, "S: 增强键是 Alt：C+Alt+J 补齐到 3 次左键");

    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('D', TRUE); Pump(2);                      /* D 已不是增强键 */
    Key('J', TRUE);  Pump(2);
    Key('J', FALSE); Pump(2);                     /* 普通点按：不补齐 */
    Key('D', FALSE); Pump(2);
    END_SCENE();
    /* D 不再进入增强模式：C+D+J 就是普通的一次左键。Caps 会话里 D 本身作为
       未映射键被屏蔽（不下发给前台），但它也不再影响后续触发键的发送。 */
    CHECK(CountVk(VK_LEFT) == 1, "S: C+D+J 只发 1 次左键（D 不再触发增强补齐）");

    /* 复位默认键位（别给以后新增的场景留坑） */
    ConfigLoadFrom(L"obj/test/__absent__.ini");
    KeyMapInit();

    /* ---- 场景AD：[AutoDisable] 名单（自动屏蔽） ----
       名单里的程序在**前台**时，Caps 开头的和弦整段不介入（hook.c 的
       AutoDisableHit 走"反着按"那条已存在的不介入路径，吞/放天然对称，
       不会造出"down 放行、up 被吞"的卡键）。
       这里测的是那条**查询**本身：用一个本进程拥有的窗口代入"前台窗口"，
       不依赖真实焦点 —— CI 的非交互会话里 SetForegroundWindow 不一定成功。 */
    {
        HWND me = CreateWindowExW(0, L"STATIC", L"adprobe", 0,
                                  0, 0, 1, 1, NULL, NULL, NULL, NULL);
        CHECK(me != NULL, "AD: 拿到本进程的窗口（代入前台窗口）");
        if (me) {
            WriteChordIni("[AutoDisable]\r\ntest_chord.exe\r\n");
            ConfigLoadFrom(L"obj/test/chordtest.ini");
            CHECK(ConfigIsAutoDisabled(me),
                  "AD: 该窗口的进程在名单里 -> 命中（它到前台时整段不介入）");
            CHECK(!ConfigIsAutoDisabled(NULL), "AD: 没有窗口 -> 不命中（NULL 防御）");
            CHECK(!ConfigIsNativeWordJump(me),
                  "AD: AutoDisable 名单不会连带命中 NativeWordJump（各名单各自独立）");
            WriteChordIni("[AutoDisable]\r\notherapp.exe\r\n");
            ConfigLoadFrom(L"obj/test/chordtest.ini");
            CHECK(!ConfigIsAutoDisabled(me), "AD: 名单里没有本进程 -> 不命中");
            DestroyWindow(me);
        }
        ConfigLoadFrom(L"obj/test/__absent__.ini");   /* 复位：别影响后面的场景 */
    }

    /* ---- 场景AG：单键切换输入法的"单击"判定（执行在 src/ime.c） ----
       判定在 hook.c，干活在 ime.c 的**专用线程**上 —— 本测试桩掉了后者（真实现
       要向别的进程的 IME 窗口发 3 条消息，既不该在单测里做，也会让用例依赖机器
       上装了什么输入法）。这里验的是"什么算单击"：
         · Caps 是和弦首键 -> 松手时本次会话没触发过任何动作即为单击（无时长上限）；
         · Shift 是**真修饰键**（系统照常用它）-> 必须"期间没按别的键"**且**
           按得够短（IME_TAP_MS）才算单击；
         · Caps 按住期间的 Shift 属于和弦（Caps+Shift+滚轮要横向），不算单击。 */
    ConfigLoadFrom(L"obj/test/__absent__.ini");
    CHECK(ConfigGetImeMode(IME_KEY_CAPS) == IME_MODE_CN &&
          ConfigGetImeMode(IME_KEY_LSHIFT) == IME_MODE_EN &&
          ConfigGetImeMode(IME_KEY_RSHIFT) == IME_MODE_CN,
          "AG: 缺省 Caps=中文 / 左Shift=英文 / 右Shift=中文");

    Reset(); ResetImeRec();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key(CLI_CAPS, FALSE); Pump(2);
    CHECK(g_imeReq[IME_KEY_CAPS] == 1, "AG: 单击 Caps -> 投递一次切换请求");

    Reset(); ResetImeRec();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key('J', TRUE);  Pump(2);
    Key('J', FALSE); Pump(2);
    Key(CLI_CAPS, FALSE); Pump(2);
    CHECK(g_imeReq[IME_KEY_CAPS] == 0, "AG: Caps+J 是和弦，松手不切输入法");
    Drain();

    Reset(); ResetImeRec();
    Key(VK_LSHIFT, TRUE);  Pump(2);
    Key(VK_LSHIFT, FALSE); Pump(2);
    CHECK(g_imeReq[IME_KEY_LSHIFT] == 1, "AG: 单击左 Shift -> 投递一次");

    Reset(); ResetImeRec();
    Key(VK_RSHIFT, TRUE);  Pump(2);
    Key(VK_RSHIFT, FALSE); Pump(2);
    CHECK(g_imeReq[IME_KEY_RSHIFT] == 1, "AG: 单击右 Shift -> 投递一次");

    Reset(); ResetImeRec();
    Key(VK_LSHIFT, TRUE); Pump(2);
    Key('A', TRUE);  Pump(2);
    Key('A', FALSE); Pump(2);
    Key(VK_LSHIFT, FALSE); Pump(2);
    CHECK(g_imeReq[IME_KEY_LSHIFT] == 0,
          "AG: Shift+A 不是单击 Shift（期间按了别的键）");

    Reset(); ResetImeRec();
    Key(VK_LSHIFT, TRUE); Pump(IME_TAP_MS + 80);   /* 按住超过"单击"时长上限 */
    Key(VK_LSHIFT, FALSE); Pump(2);
    CHECK(g_imeReq[IME_KEY_LSHIFT] == 0,
          "AG: Shift 按住超过 IME_TAP_MS -> 当修饰键用，不切");

    Reset(); ResetImeRec();
    Key(CLI_CAPS, TRUE); Pump(2);
    Key(VK_LSHIFT, TRUE);  Pump(2);
    Key(VK_LSHIFT, FALSE); Pump(2);
    Key(CLI_CAPS, FALSE); Pump(2);
    CHECK(g_imeReq[IME_KEY_LSHIFT] == 0,
          "AG: Caps 按住期间的 Shift 属于和弦，不算单击");
    CHECK(g_imeReq[IME_KEY_CAPS] == 1,
          "AG: 但 Caps 这一按没触发任何动作 -> 松手仍算单击 Caps");
    Drain();

    Reset(); ResetImeRec();
    Key(VK_LSHIFT, TRUE);  Pump(2);
    Key(VK_RSHIFT, TRUE);  Pump(2);        /* 两个 Shift 同时按 = 组合 */
    Key(VK_RSHIFT, FALSE); Pump(2);
    Key(VK_LSHIFT, FALSE); Pump(2);
    CHECK(g_imeReq[IME_KEY_LSHIFT] == 0 && g_imeReq[IME_KEY_RSHIFT] == 0,
          "AG: 两个 Shift 同时按 -> 不判定");

    /* 配置里关掉 -> 一次都不投递（钩子路径上连配置查询都不做） */
    WriteChordIni("[General]\r\nImeCapsMode = 0\r\nImeLShiftMode = 0\r\nImeRShiftMode = 0\r\n");
    ConfigLoadFrom(L"obj/test/chordtest.ini");
    Reset(); ResetImeRec();
    Key(CLI_CAPS, TRUE);   Pump(2);
    Key(CLI_CAPS, FALSE);  Pump(2);
    Key(VK_LSHIFT, TRUE);  Pump(2);
    Key(VK_LSHIFT, FALSE); Pump(2);
    CHECK(g_imeReq[IME_KEY_CAPS] == 0 && g_imeReq[IME_KEY_LSHIFT] == 0,
          "AG: 三个键都设成 0（不处理）-> 不投递任何请求");
    ConfigLoadFrom(L"obj/test/__absent__.ini");   /* 复位：别影响后面的场景 */

    /* ---- 场景W：**先按修饰键、后按 C**（P1-1 回归） ----
       实测缺陷：按住 Alt 不放、再按 C、然后点按 J，**只发 1 次左键**（本该
       补齐到 3 次）。根因是当时并行维护了两份修饰状态：一份"此刻按住"
       （downMask），一份"本次和弦内按下过"的门闩（pendMask）。两者本来就
       同步置位、同步清除（恒等），偏偏引擎复位（按 C）会**单独清掉门闩**
       —— 而那一刻 Alt 已经按着、之后不再产生 keydown，于是本次 C 会话内
       增强模式永远不成立。
       现在只保留"此刻按住"一份，按 C 不再动它（见 keymap.c 的 ModeKeyEvent
       与 main.c 的 SnapMods）。顺带把滚轮与点按的修饰判定统一到同一个查询 ——
       否则会出现"滚轮算增强、点按不算"的分裂。
       下面两段是同一件事的两个顺序，必须都绿：前者是刚修的缺陷，后者是
       一直正常的老路径，防止修前面时把后面改坏。 */
    Reset();
    KeyAlt(VK_LMENU, TRUE); Pump(2);      /* 先按修饰键 */
    Key(CLI_CAPS, TRUE);    Pump(2);      /* 后按 C：关键就是这个顺序 */
    Key('J', TRUE);  Pump(2);
    Key('J', FALSE); Pump(2);             /* 短点 -> 应补齐到 3 次 */
    KeyAlt(VK_LMENU, FALSE); Pump(2);
    END_SCENE();
    CHECK(CountVk(VK_LEFT) == 3,
          "W: 先按 Alt 再按 C，点按 J 仍补齐 3 次（P1-1：修饰状态只有一份）");

    Reset();
    Key(CLI_CAPS, TRUE); Pump(2);         /* 老路径：先 C 后 Alt */
    KeyAlt(VK_LMENU, TRUE); Pump(2);
    Key('J', TRUE);  Pump(2);
    Key('J', FALSE); Pump(2);
    KeyAlt(VK_LMENU, FALSE); Pump(2);
    END_SCENE();
    CHECK(CountVk(VK_LEFT) == 3,
          "W: 先按 C 再按 Alt 同样补齐 3 次（老路径未回归）");

    /* ---- 场景V：横向滚动的**注入方向**（与系统约定一致） ----
       "横向滚动的方向反了" —— 修好之后：滚轮**向上** = 向左（负 delta），
       向下 = 向右（正 delta）。这不是随便定的：`Shift + 滚轮` 在浏览器 /
       资源管理器 / 表格里就是这个方向（Firefox 官方快捷键表明写
       `Shift + 上滚 = 向左滚动`），照抄系统约定用户才不用重建肌肉记忆。
       这里直接查注入出去的横轴刻度符号（计数钩子只数 LLMHF_INJECTED）。 */
    Reset();
    Pump(150); Sink();                            /* 冲掉残留请求 */
    TstSandboxWheelPad();                         /* 横轴注入也要先收焦点/光标（见 test_sandbox.h） */
    ResetWheelRec();
    ActWheelPostH(120, 1);                        /* 物理上滚 */
    Pump(100); Drain();
    CHECK(g_whInj == 1 && g_whSum < 0,
          "V: 滚轮向上 -> 注入向左的横轴刻度（负 delta）");
    ResetWheelRec();
    ActWheelPostH(-120, 1);                       /* 物理下滚 */
    Pump(100); Drain();
    CHECK(g_whInj == 1 && g_whSum > 0,
          "V: 滚轮向下 -> 注入向右的横轴刻度（正 delta）");
    CHECK(g_wheelInj == 0, "V: 横向不会误发到纵轴");


    /* ---- 场景X：反着按 —— Caps 不是本次和弦的第一个键 ----
       实测缺陷：**先按 Alt、再按 Caps，然后先松开 Alt** ——
         · Alt down 时 Caps 还没按（g_cMod 为假）→ 事件被放行，系统看到了 Alt 按下；
         · 之后 Caps 按住期间松开 Alt → 那次 keyup 被"C 按住期间修饰键不外泄"
           吞掉，而往后没有任何人补发 Alt 的抬起 → **目标程序里 Alt 永久按下**。
         现象就是"Alt+caps+J 松手会卡住 Alt"。

       现在的规则：**只拦截 Caps 开头的和弦**。Caps 按下时若
       已有映射相关的键按住，整条会话都不介入 —— 所有键按系统原生行为走，
       天然对称，也就不会有一吞一放的错位。

       断言用**钩子返回值**（1=吞、0=放行）：这是"吞放是否配对"的唯一可靠
       观测手段 —— 只要 Alt 的 down 与 up 都返回 0（都放行），系统侧就不会
       残留"Alt 按着"的状态。 */
    Reset();
    CHECK(Sim(VK_LMENU, TRUE) == 0, "X: 先按 Alt -> 放行（系统看到 Alt down）");
    CHECK(Sim(CLI_CAPS, TRUE) == 0,
          "X: 反着按 Caps 不介入 -> 放行（CapsLock 保持原功能）");
    CHECK(Sim('J', TRUE) == 0 && Sim('J', FALSE) == 0,
          "X: 不介入期间触发键原样放行（J 不变成 Caps+J）");
    CHECK(Sim(VK_LMENU, FALSE) == 0,
          "X: **Alt 抬起也放行** —— 与它的 down 配对（卡键的根因就在这里）");
    CHECK(Sim(CLI_CAPS, FALSE) == 0, "X: Caps 抬起同样放行（与按下对称）");
    Pump(60); Drain();
    CHECK(CountVk(VK_LEFT) == 0, "X: 反着按不触发任何映射动作");
    CHECK(!g_cMod && !ModeDown(MODE_ENHANCE),
          "X: 反着按不留任何内部状态（增强模式未生效）");

    /* 反着按的另一种：先按触发键再按 Caps。同样不介入 —— 否则那个触发键的
       up 会被吞（它的 down 已经被系统看到），又是一个孤立事件。 */
    Reset();
    CHECK(Sim('J', TRUE) == 0, "X: 先按 J -> 放行");
    CHECK(Sim(CLI_CAPS, TRUE) == 0, "X: 再按 Caps 仍不介入");
    CHECK(Sim('J', FALSE) == 0, "X: J 抬起不被吞（与它的 down 配对）");
    CHECK(Sim(CLI_CAPS, FALSE) == 0, "X: Caps 抬起放行");
    Pump(60); Drain();
    CHECK(CountVk(VK_LEFT) == 0, "X: 先按触发键的组合同样不产生映射动作");

    /* ---- 场景Y：正着按（Caps 第一个键）—— 吞放必须成对 ----
       "只拦截 Caps 开头"就意味着 Caps 之后按下的修饰键**要被拦**（不能外泄），
       但拦的时候 down/up 必须一致：只吞 down 会让系统认为它一直按着，
       只吞 up 则会漏一个孤立抬起给目标程序。 */
    Reset();
    CHECK(Sim(CLI_CAPS, TRUE) == 1, "Y: Caps 是第一个键 -> 介入（吞）");
    CHECK(Sim(VK_LMENU, TRUE) == 1, "Y: 会话内按 Alt -> 吞（不外泄）");
    CHECK(Sim('J', TRUE) == 1 && Sim('J', FALSE) == 1, "Y: 触发键 J 也被吞");
    /* 注意这里**不给 Pump 间隔**：让三条消息（Caps down / J down / J up）
       与 Alt 抬起挤在同一批里处理，正是"点按 J 后立刻松 Alt"的极端情形。
       修饰快照必须来自钩子的事件时刻，主线程现读会读到 Alt 已松。 */
    CHECK(Sim(VK_LMENU, FALSE) == 1, "Y: Alt 抬起照样吞（与按下配对）");
    CHECK(Sim(CLI_CAPS, FALSE) == 1, "Y: Caps 抬起被吞");
    Pump(60); Drain();
    CHECK(CountVk(VK_LEFT) == 3,
          "Y: Caps+Alt+点按 J 仍补齐 3 次（修对称性没有改坏功能）");

    /* ---- 场景Z：先松 Caps、再松修饰键 —— up 也要沿用 down 的决定 ----
       进入会话后 g_cMod 在 Caps 抬起那一刻就变假了，此时修饰键的 up 若按
       "g_cMod 为假就放行"处理，就会漏一个孤立抬起给目标程序（down 被吞、
       up 放行）。正确做法是记账：**down 被吞过的，up 也必须吞**。 */
    Reset();
    CHECK(Sim(CLI_CAPS, TRUE) == 1, "Z: Caps 先按 -> 介入");
    CHECK(Sim(VK_LCONTROL, TRUE) == 1, "Z: 会话内按 Ctrl -> 吞");
    CHECK(Sim(CLI_CAPS, FALSE) == 1, "Z: 先松 Caps（会话结束）");
    CHECK(Sim(VK_LCONTROL, FALSE) == 1,
          "Z: **Caps 已松开，Ctrl 抬起仍须吞**（沿用 down 的决定，不留半截）");
    Pump(60); Drain();
    CHECK(!ModeDown(MODE_ENHANCE), "Z: 会话结束后无残留修饰状态");

    /* ---- 场景AW：卡键断根 —— 记账只认"这一次按下" ----
       真实故障链：漏收一次抬起（主线程停顿期间系统跳过钩子、锁屏、虚拟机抓走
       键盘）会让跨按下的吞放记录永久留着；之后用户真的按一下那个键（down 放行），
       它的 up 却撞上残留记录被吞掉 —— 系统侧从此认为该键一直按着。再往后每次按
       Caps 都被判成"反着按"整段放行，映射就此失效，只能重启或外部清卡键工具
       才修得回来。三条都要钉住：
         ① 漏收抬起留下的记账，不许吃掉**下一次**按住的抬起；
         ② 播种态（锁屏/暂停复位时按"系统认为按着"播进来的）不参与"反着按"判定；
         ③ 真被挡住时，日志里必须直接点名是哪个键。 */
    Reset();
    CHECK(Sim(CLI_CAPS, TRUE) == 1, "AW: Caps 先按 -> 介入");
    CHECK(Sim(VK_LMENU, TRUE) == 1, "AW: 弦内 Alt 按下被吞（记账）");
    CHECK(Sim(CLI_CAPS, FALSE) == 1, "AW: 松 Caps 结束会话");
    /* 制造故障前态：Alt 的抬起"漏收"（不送事件），系统侧也因为 down 被吞而不知道
       它按着 —— 接下来用户真实按一次 Alt，down 放行、它的 up 必须同样放行。 */
    t_sys[VK_LMENU] = 0;
    CHECK(Sim(VK_LMENU, TRUE) == 0, "AW: 弦外 Alt 按下放行（系统看到 down）");
    CHECK(Sim(VK_LMENU, FALSE) == 0,
          "AW: **它的抬起也必须放行** —— 残留记账不许吞掉下一次按住的抬起");
    CHECK(t_sys[VK_LMENU] == 0 && g_phys[VK_LMENU] == 0,
          "AW: 系统侧与物理表都没有残留按住（不会卡键）");
    Pump(60); Drain();

    /* ② 播种态：系统说按着、我们没亲见过按下 -> 不当作"用户先按住了映射键" */
    Reset();
    t_sys[VK_LMENU] = 1;           /* 系统认为 Alt 一直按着（外部卡键） */
    g_phys[VK_LMENU] = 2;          /* 但那是复位时"播种"进来的，没亲见按下 */
    CHECK(Sim(CLI_CAPS, TRUE) == 1 && g_cMod,
          "AW: 播种态不挡 Caps —— 外部卡键不会把映射永久焊死");
    Sim(CLI_CAPS, FALSE);
    Pump(60); Drain();
    CHECK(t_sys[VK_LMENU] == 1, "AW: 播种态本身不被改写（只是不参与判定）");

    /* ③ 真被挡住（亲见按下 + 系统也认为按着）时：日志必须点名那个键 */
    Reset();
    {
        if (g_state.paused) ApplyPauseState();
        if (g_recording.load()) RecToggle(REC_SRC_CHORD);
        RecToggle(REC_SRC_TRAY);
        WCHAR logW[MAX_PATH];
        wcscpy_s(logW, MAX_PATH, g_logPath);   /* 开记录后先取路径：下面还会再开一次 */

        t_sys[VK_LMENU] = 1;
        g_phys[VK_LMENU] = 1;
        s_physTick[VK_LMENU] = GetTickCount64();
        CHECK(Sim(CLI_CAPS, TRUE) == 0, "AW: 真按住 Alt 时 Caps 仍按「反着按」放行");
        Sim(CLI_CAPS, FALSE);
        CHECK(LogHasIn(logW, "Caps 不介入：ALT(0xA4) 按住中"),
              "AW: 日志直接点名挡住 Caps 的键（不必再猜是谁）");
        CHECK(LogHasIn(logW, "按下 "), "AW: 日志带上按下时长（一眼分辨人手按着还是幽灵）");

        RecToggle(REC_SRC_TRAY);
        CHECK(!g_recording.load(), "AW: 收尾 —— 记录已关闭");
        t_sys[VK_LMENU] = 0;
        g_phys[VK_LMENU] = 0;
        s_physTick[VK_LMENU] = 0;
        g_balloonPath[0] = 0;   /* 结束记录会留下"点开这份日志"的气泡目标，清掉 */
    }
    Pump(60); Drain();

    /* ---- 场景AA：残留自愈 ----
       物理表说"某键按着"、系统并不认为按着 —— 那是我们漏收过抬起事件
       （例如锁屏时松开）。这种残留若不清，往后每次 Caps 都被判成"反着按"
       而跳过，表现为 Caps 突然完全失效。所以判据里要顺手修正它。 */
    Reset();
    memset((void*)g_phys, 0, sizeof(g_phys));
    g_phys[VK_LMENU] = 1;          /* 伪造：物理表说 Alt 按着 */
    t_sys[VK_LMENU] = 0;           /* 但系统并不认为按着 = 残留 */
    CHECK(Sim(CLI_CAPS, TRUE) == 1,
          "AA: 物理表残留不会永久挡住 Caps（判据交叉校验后自愈）");
    CHECK(g_phys[VK_LMENU] == 0, "AA: 残留的物理位已被修正");
    Sim(CLI_CAPS, FALSE);
    Pump(60); Drain();

    /* ---- 场景AE：把焦点窗口挪到光标处（C+Q）----
       这个动作不发任何键，风险全在"几何"上，所以分两段测：
         ① 纯函数 WinComputePlacement：多显示器（含副屏在左的**负坐标**）、
            任务栏挤掉的高度、窗口比工作区还大 —— 不需要真窗口就能全覆盖；
         ② 真窗口端到端：窗口扔到屏幕外 → 拉回后**左上角对准光标**且整窗可见
            （"窗口被拖出屏幕外、拽不回来"那个用途），外加两类"不老实"的程序：
            自己改尺寸的（不影响落点）、又把自己挪走的（回读锚点后重试拉回）。
       窗口用**自己注册的类 + 自己的窗口过程**：借 main.c 的 WndProc 会在
       WM_DESTROY 里 PostQuitMessage，把测试的消息循环打掉。 */
    {
        RECT work; POINT cur, dst;

        /* 先钉住"接线"：键位表把 Q 接到这个动作上，且属性是"单发、不吃选区、
           不发键"。这些是数据，最容易在改键位时被顺手改坏。 */
        CHECK(ActOfVk('Q') == ACT_MOVEWIN, "AE: 触发键 Q -> 挪窗口动作");
        CHECK(ActHasFlag(ACT_MOVEWIN, ACTF_MOVEWIN) &&
              ActHasFlag(ACT_MOVEWIN, ACTF_SINGLE_SHOT) &&
              ActHasFlag(ACT_MOVEWIN, ACTF_NO_SHIFT),
              "AE: 属性 = 由 winmove 执行 + 单发 + 不吃选区修饰");
        CHECK(ActOutVk(ACT_MOVEWIN) == 0, "AE: 该动作不发任何键");

        work.left = 0; work.top = 0; work.right = 1920; work.bottom = 1080;
        cur.x = 1000; cur.y = 200;
        WinComputePlacement(&work, cur, 800, 600, &dst);
        CHECK(dst.x == 1000 && dst.y == 200, "AE: 单屏 -> 左上角对齐光标");

        cur.y = 500;                                  /* 再往下就放不下了 */
        WinComputePlacement(&work, cur, 800, 600, &dst);
        CHECK(dst.x == 1000 && dst.y == 480,
              "AE: 下边放不下 -> 只往上钳到贴住工作区底");

        cur.x = 10; cur.y = 10;                       /* 光标贴左上角 */
        WinComputePlacement(&work, cur, 800, 600, &dst);
        CHECK(dst.x == 10 && dst.y == 10, "AE: 光标贴左上角 -> 就放在那儿");

        cur.x = 1910; cur.y = 1070;                   /* 光标贴右下角 */
        WinComputePlacement(&work, cur, 800, 600, &dst);
        CHECK(dst.x == 1120 && dst.y == 480, "AE: 光标贴右下角 -> 整窗仍在工作区内");

        cur.x = 960; cur.y = 540;                     /* 窗口比工作区还大 */
        WinComputePlacement(&work, cur, 2000, 1200, &dst);
        CHECK(dst.x == 0 && dst.y == 0,
              "AE: 窗口大于工作区 -> 左上角对齐（不推出屏幕）");

        /* 副屏在右：光标在第二块屏上，窗口必须落到那一块里（本功能的主用途） */
        work.left = 1920; work.right = 3840;
        cur.x = 2500; cur.y = 400;
        WinComputePlacement(&work, cur, 800, 600, &dst);
        CHECK(dst.x == 2500 && dst.y == 400 &&
              dst.x >= work.left && dst.x + 800 <= work.right,
              "AE: 副屏在右 -> 落在光标那一块屏内");

        /* 副屏在左：Windows 里左侧/上方的副屏坐标是**负数**，别当成越界值 */
        work.left = -1920; work.right = 0;
        cur.x = -1000; cur.y = 300;
        WinComputePlacement(&work, cur, 640, 480, &dst);
        CHECK(dst.x == -1000 && dst.y == 300 &&
              dst.x >= work.left && dst.x + 640 <= work.right,
              "AE: 副屏在左（负坐标）-> 同样落在该屏内");

        /* 任务栏占掉底部：工作区比显示器矮，窗口不许压到任务栏上 */
        work.left = 0; work.right = 1920; work.bottom = 1040;
        cur.x = 960; cur.y = 1030;
        WinComputePlacement(&work, cur, 800, 600, &dst);
        CHECK(dst.x == 960 && dst.y == 440 && dst.y + 600 == work.bottom,
              "AE: 有任务栏 -> 下沿贴工作区，不压任务栏");

        /* ---- 真窗口：扔到屏幕外 -> 拉回光标处 ---- */
        POINT saveCur;
        GetCursorPos(&saveCur);
        MONITORINFO mi;
        memset(&mi, 0, sizeof(mi));
        mi.cbSize = sizeof(mi);
        HMONITOR hMon = MonitorFromPoint(saveCur, MONITOR_DEFAULTTONEAREST);
        POINT tgt = saveCur;
        if (hMon && GetMonitorInfoW(hMon, &mi)) {      /* 光标放在工作区正中 */
            tgt.x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left) / 2;
            tgt.y = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top) / 2;
        }
        WNDCLASSW wc2 = {0};
        wc2.lpfnWndProc = MoveProbeProc;
        wc2.hInstance = GetModuleHandleW(NULL);
        wc2.lpszClassName = L"CapsEnhanceWinMove";
        RegisterClassW(&wc2);
        HWND w = CreateWindowW(L"CapsEnhanceWinMove", L"CapsEnhance 测试 - winmove",
                               WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                               -4000, -4000, 400, 300,
                               NULL, NULL, GetModuleHandleW(NULL), NULL);
        CHECK(w != NULL, "AE: 测试窗口创建成功");
        if (w) {
            RECT wr;
            GetWindowRect(w, &wr);
            CHECK(wr.right <= mi.rcWork.left,
                  "AE: 前置条件 —— 窗口确实在屏幕外（工作区左侧之外）");
            SetCursorPos(tgt.x, tgt.y);
            Pump(30);
            GetCursorPos(&tgt);          /* 以**实际**光标为准：别的进程可能挪过它 */
            POINT c0 = tgt, c1;
            CHECK(WinMoveWindowToCursor(w) != FALSE, "AE: 屏幕外的窗口 -> 移动成功");
            Pump(30);
            GetCursorPos(&c1);           /* 光标若在测试期间被移动，对准断言就不成立 */
            BOOL curStable = (c0.x == c1.x && c0.y == c1.y);
            tgt = c1;
            GetWindowRect(w, &wr);
            printf("       (拉回后: 光标=%d,%d rect=%d,%d,%d,%d)%s\n",
                   (int)tgt.x, (int)tgt.y, (int)wr.left, (int)wr.top,
                   (int)wr.right, (int)wr.bottom, curStable ? "" : "  （光标被移动，跳过对准断言）");
            CHECK(wr.left >= mi.rcWork.left && wr.top >= mi.rcWork.top &&
                  wr.right <= mi.rcWork.right && wr.bottom <= mi.rcWork.bottom,
                  "AE: 拉回后整窗可见（完全落在工作区内）");
            CHECK(!curStable || PlacementMatches(&mi.rcWork, tgt, wr),
                  "AE: 拉回后落点 = 既定规则（左上角对齐光标，放不下就钳进工作区）");
            /* 同样要看 curStable：否则只要有别的进程（用户自己）动了一下鼠标，
               tgt 就已经不是我们刚刚对准的那个点了 —— 这条断言会把用户的鼠标动作
               当成自己的失败（CI 上没人碰鼠标，本机调试时却经常碰）。 */
            CHECK(!curStable || (tgt.x >= wr.left && tgt.x < wr.right &&
                  tgt.y >= wr.top && tgt.y < wr.bottom),
                  "AE: 光标仍在窗口内（伸手就能抓到）");

            /* 最大化：位置由系统按显示器算、给它的 (x,y) 会被忽略，所以挪到
               **另一块显示器**必须先还原再挪 —— 但挪完要还回去，不能顺手取消
               用户的最大化状态。
               ★ 这一条必须让光标落在窗口**所在显示器之外**：光标与本窗口同屏时
               C+Q 会直接拦下不做还原（见下一条断言），走不到这条路。 */
            ShowWindow(w, SW_MAXIMIZE);
            Pump(20);   /* 只等"最大化生效"所需（真最大化会闪一下屏，压到最短） */
            CHECK(IsZoomed(w) != FALSE, "AE: 前置条件 —— 窗口已最大化");
            {
                /* 找一块**别的**显示器上的落点；找不到（单显示器）就跳过这一条，
                   不假红 —— 单显示器机器上"挪到别的屏"本来就不成立。 */
                POINT other;
                BOOL haveOther = FALSE;
                HMONITOR hSelfMon = MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST);
                EnumMonitorsForOther(hSelfMon, &other, &haveOther);
                if (haveOther) {
                    SetCursorPos(other.x, other.y);
                    Pump(30);
                    WinMoveWindowToCursor(w);
                    Pump(80);
                    CHECK(IsZoomed(w) != FALSE, "AE: 最大化的窗口挪完仍是最大化");
                    RECT wr2;
                    GetWindowRect(w, &wr2);
                    CHECK(MonitorFromRect(&wr2, MONITOR_DEFAULTTONEAREST) ==
                          MonitorFromPoint(other, MONITOR_DEFAULTTONEAREST),
                          "AE: 最大化窗口挪到了光标所在的另一块显示器");
                } else {
                    printf("       (只有一块显示器：跳过\"最大化窗口挪到另一屏\")\n");
                }
            }

            /* ★★ 最大化 + **光标就在它自己那块屏**上：不许有任何还原/最大化动作。
               这是 bug 现场：「最大化窗口的 C+Q 也会抖动」—— 原流程是
               SW_RESTORE → SetWindowPos → SW_MAXIMIZE，落点其实一模一样，
               用户只看到小窗口闪一帧。
               判据不能只看矩形：动了一圈再铺回去，矩形**完全一样**。
               所以数 `WM_WINDOWPOSCHANGED`（`g_posChanged`）：要求一次都没有。
               （这条在单显示器机器上同样成立 —— 光标与窗口必然同屏。） */
            ShowWindow(w, SW_MAXIMIZE);
            Pump(20);
            CHECK(IsZoomed(w) != FALSE, "AE: 前置条件 —— 窗口已最大化（同屏用例）");
            {
                RECT before, after;
                GetWindowRect(w, &before);
                POINT onSelf = { before.left + 80, before.top + 60 };
                SetCursorPos(onSelf.x, onSelf.y);
                Pump(15);
                GetCursorPos(&onSelf);          /* 以实际光标为准 */
                g_posChanged = 0;
                WinMoveWindowToCursor(w);
                Pump(60);
                GetWindowRect(w, &after);
                CHECK(EqualRect(&before, &after) != FALSE,
                      "AE: 最大化窗口同屏 -> 矩形一点没变");
                CHECK(g_posChanged == 0,
                      "AE: 最大化窗口同屏 -> 连一次位置变化都没发生（不还原、不再最大化）");
                CHECK(IsZoomed(w) != FALSE,
                      "AE: 最大化窗口同屏 -> 最大化状态当然也还在");
            }

            /* ★ 全屏窗口：**不许动**（bug 现场：「在本窗口已经全屏时按 C+Q 不再响应，
               挪跟没挪一样，只会抖动一下」）。
               全屏窗口在系统眼里就是"最大化铺满"，照原流程走是
               SW_RESTORE → SetWindowPos → SW_MAXIMIZE 又铺回原位，
               用户只看到一次还原/最大化重绘 = "抖动一下"。
               判据复用 drag.c 那条（WinIsFullscreen：窗口矩形 == rcMonitor）——
               这里把窗口**真的**铺满整块显示器（用 rcMonitor，盖住任务栏那一侧），
               然后要求：谓词认它、WinMoveWindowToCursor 返回 FALSE、且矩形**一点没变**。
               最后一条是关键：只断言返回值的话，"动了但动了等于没动"照样能过。 */
            ShowWindow(w, SW_RESTORE);
            Pump(20);
            SetWindowPos(w, NULL, mi.rcMonitor.left, mi.rcMonitor.top,
                         (int)(mi.rcMonitor.right - mi.rcMonitor.left),
                         (int)(mi.rcMonitor.bottom - mi.rcMonitor.top),
                         SWP_NOZORDER | SWP_NOACTIVATE);
            Pump(30);
            {
                RECT fr, fr2;
                GetWindowRect(w, &fr);
                CHECK(WinIsFullscreen(w) != FALSE,
                      "AE: 前置条件 —— 窗口已铺满整块显示器（rcMonitor）");
                SetCursorPos(tgt.x, tgt.y);
                Pump(20);
                BOOL moved = WinMoveWindowToCursor(w);
                Pump(60);
                GetWindowRect(w, &fr2);
                CHECK(moved == FALSE, "AE: 全屏窗口 -> 不做移动（返回失败）");
                CHECK(EqualRect(&fr, &fr2) != FALSE,
                      "AE: 全屏窗口矩形**一点没变**（没有还原/最大化那一抖）");
            }

            /* 反向对照：**工作区大小**（rcWork，差一个任务栏）不算全屏 ——
               那是普通最大化，必须照旧能挪。少了这一条，把谓词写成">= 工作区"
               之类的宽松版本也能全绿。
               注意这里只验"谓词不误杀"，不去验移动结果：Windows 会把"和 rcMonitor
               等宽等高、只是位置不同"的窗口吸附成最大化，几何结果不稳定，
               断言它就成了测系统行为而不是测我们的代码。 */
            ShowWindow(w, SW_RESTORE);
            Pump(30);
            SetWindowPos(w, NULL, mi.rcWork.left, mi.rcWork.top,
                         (int)(mi.rcWork.right - mi.rcWork.left),
                         (int)(mi.rcWork.bottom - mi.rcWork.top),
                         SWP_NOZORDER | SWP_NOACTIVATE);
            Pump(30);
            if (!EqualRect(&mi.rcWork, &mi.rcMonitor)) {
                /* 本机有任务栏：工作区比整屏矮 → 必须是"不是全屏" */
                CHECK(WinIsFullscreen(w) == FALSE,
                      "AE: 铺满**工作区**（比全屏矮一个任务栏）不算全屏");
            } else {
                /* 无任务栏的机器：rcWork == rcMonitor，这个窗口本来就是全屏 */
                CHECK(WinIsFullscreen(w) != FALSE,
                      "AE: 无任务栏（rcWork == rcMonitor）-> 铺满即为全屏");
            }

            /* ① 挪过去之后**自己改尺寸**（实测 CLaunch 跨不同缩放比例的屏就是这样：
               保持物理尺寸不变，逻辑尺寸 578x437 → 495x374）。落点改成"左上角对齐
               光标"之后它**不该**影响落点 —— 这正是换规则要证明的事。 */
            ShowWindow(w, SW_RESTORE);
            Pump(30);
            SetWindowPos(w, NULL, -4000, -4000, 400, 300,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            Pump(30);
            SetCursorPos(tgt.x, tgt.y);
            Pump(30);
            GetCursorPos(&tgt);          /* 同上：用实际光标位置做判据 */
            c0 = tgt;
            g_shrinkOnMove = 1;                 /* 下一次移动后自己缩成 360x260 */
            CHECK(WinMoveWindowToCursor(w) != FALSE,
                  "AE: 会自己改尺寸的程序 -> 调用成功");
            Pump(60);
            GetCursorPos(&c1);
            curStable = (c0.x == c1.x && c0.y == c1.y);
            tgt = c1;
            GetWindowRect(w, &wr);
            printf("       (改尺寸后: 光标=%d,%d rect=%d,%d,%d,%d)%s\n",
                   (int)tgt.x, (int)tgt.y, (int)wr.left, (int)wr.top,
                   (int)wr.right, (int)wr.bottom, curStable ? "" : "  （光标被移动，跳过对准断言）");
            CHECK((int)(wr.right - wr.left) == 360 && (int)(wr.bottom - wr.top) == 260,
                  "AE: 前置条件 —— 窗口确实自己缩成了 360x260");
            CHECK(!curStable || PlacementMatches(&mi.rcWork, tgt, wr),
                  "AE: 对方改尺寸也不影响落点（按新尺寸算出的落点一致）");

            /* ② 挪过去之后**又把自己挪走**（带吸附/跟随行为的启动器、面板）。
               这种只能靠"回读锚点 + 再发一次"；一次调用要能收敛（≤3 次）。 */
            SetWindowPos(w, NULL, -4000, -4000, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            Pump(30);
            SetCursorPos(tgt.x, tgt.y);
            Pump(30);
            GetCursorPos(&tgt);
            g_jumpOnMove = 1;                   /* 下一次移动后自己跳 +150,+120 */
            CHECK(WinMoveWindowToCursor(w) != FALSE,
                  "AE: 会把自己挪走的程序 -> 调用成功");
            Pump(60);
            GetWindowRect(w, &wr);
            printf("       (自挪后: 光标=%d,%d rect=%d,%d,%d,%d)\n",
                   (int)tgt.x, (int)tgt.y, (int)wr.left, (int)wr.top,
                   (int)wr.right, (int)wr.bottom);
            CHECK(PlacementMatches(&mi.rcWork, tgt, wr),
                  "AE: 对方自己挪走后被重试拉回（回读锚点生效）");

            DestroyWindow(w);
        }
        SetCursorPos(saveCur.x, saveCur.y);            /* 还原用户的光标位置 */
    }

    /* ---- 场景AF：Caps + 左键拖动挪窗口 ----
       直接喂鼠标事件给生产的鼠标钩子过程（flags=0 = 非注入）：
         LBUTTONDOWN(Caps 按着) -> 接管并吞掉；MOUSEMOVE -> 放行 + 拖拽通道
         按"抓取基准 + 位移"挪窗口；LBUTTONUP -> 吞掉（与按下配对）并收手。
       测试窗口必须是 **topmost**：WindowFromPoint 返回最上层的窗口，
       控制台或别的窗口压在上面就测不准。 */
    {
        WNDCLASSW wc3 = {0};
        wc3.lpfnWndProc = DefWindowProcW;
        wc3.hInstance = GetModuleHandleW(NULL);
        wc3.lpszClassName = L"CapsEnhanceDragProbe";
        RegisterClassW(&wc3);
        /* 槽位 1（横幅下面一格）：位置不参与任何断言，只求小、贴左上角 */
        RECT drc;
        TstCornerRect(320, 220, 1, &drc);
        HWND w = CreateWindowExW(WS_EX_TOPMOST, L"CapsEnhanceDragProbe",
                                 L"CapsEnhance 测试 - drag",
                                 WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                 drc.left, drc.top, 320, 220,
                                 NULL, NULL, GetModuleHandleW(NULL), NULL);
        CHECK(w != NULL, "AF: 测试窗口创建成功");
        if (w) {
            SetWindowPos(w, NULL, drc.left, drc.top, 320, 220, SWP_NOZORDER | SWP_NOACTIVATE);
            Pump(30);
            RECT r0;
            GetWindowRect(w, &r0);
            POINT in = { r0.left + 120, r0.top + 80 };   /* 窗口内的一点 */

            /* ① 内置默认黑名单：**两份段都不写也要生效**（取自 AltSnap 的默认值）。
               窗口名单：任务栏（Shell_TrayWnd）是 AltSnap Windows 列表里的类名，
               用它当"必中"的样本最稳 —— 它一定存在。 */
            WriteChordIni("[General]\r\n");
            ConfigLoadFrom(L"obj/test/chordtest.ini");
            HWND tray = FindWindowW(L"Shell_TrayWnd", NULL);
            CHECK(tray != NULL && ConfigIsDragBlacklisted(tray),
                  "AF: 窗口名单内置默认命中任务栏（取自 AltSnap 的 Shell_TrayWnd）");
            CHECK(!ConfigIsDragBlacklisted(w), "AF: 普通窗口不在默认黑名单里");

            /* ② 两份名单**各自独立**：
               · 只把本窗口的类名写进 [DragWindowBlacklist] -> 命中（窗口名单生效）；
               · 换成只写进程名，且进程名不是本测试进程 -> 不命中（证明是**两份**，
                 不是"任一份非空就全算命中"）。 */
            WriteChordIni("[DragWindowBlacklist]\r\nCapsEnhanceDragProbe\r\n");
            ConfigLoadFrom(L"obj/test/chordtest.ini");
            CHECK(ConfigIsDragBlacklisted(w),
                  "AF: [DragWindowBlacklist] 写窗口类 -> 命中");
            /* 窗口名单被显式写成空的（段还在）-> 该类名不再命中，
               而进程名单仍是内置默认 -> 探针进程也不在进程名单里 */
            WriteChordIni("[DragWindowBlacklist]\r\n[DragProcessBlacklist]\r\n");
            ConfigLoadFrom(L"obj/test/chordtest.ini");
            CHECK(!ConfigIsDragBlacklisted(w),
                  "AF: 两份都写成空段 -> 不再命中（段存在即以文件为准）");
            CHECK(tray != NULL && !ConfigIsDragBlacklisted(tray),
                  "AF: 窗口名单被清空 -> 任务栏也不再命中（各自独立回落）");

            /* ③ 进程名单：用本测试进程的 exe 名当样本（一定存在、也一定不在默认名单里） */
            {
                WCHAR me[MAX_PATH] = L"";
                GetModuleFileNameW(NULL, me, MAX_PATH);
                WCHAR* sl = wcsrchr(me, L'\\');
                const WCHAR* myExe = sl ? sl + 1 : me;
                WCHAR ini[512];
                _snwprintf_s(ini, 512, _TRUNCATE,
                             L"[DragWindowBlacklist]\r\n[DragProcessBlacklist]\r\n%s\r\n",
                             myExe);
                char u8[1024];
                WideCharToMultiByte(CP_UTF8, 0, ini, -1, u8, 1024, NULL, NULL);
                WriteChordIni(u8);
                ConfigLoadFrom(L"obj/test/chordtest.ini");
                CHECK(ConfigIsDragBlacklisted(w),
                      "AF: [DragProcessBlacklist] 写进程名 -> 命中");
            }

            /* ④ 不认识的段名一律忽略（不再为旧段名留兼容入口 —— 本程序只有作者
               一个人用，配置随版本改即可）。用"旧段名 + 本该命中的条目"当样本：
               命中 = 兼容还在，不命中 = 真的被忽略了。 */
            WriteChordIni("[DragBlacklist]\r\nCapsEnhanceDragProbe\r\n");
            ConfigLoadFrom(L"obj/test/chordtest.ini");
            CHECK(!ConfigIsDragBlacklisted(w),
                  "AF: 未知段名被忽略（旧 [DragBlacklist] 不再认）");

            /* ⑤⑥ 的探测点必须真的落在我们的窗口上：被别的置顶窗口盖住时整体
               跳过（见 EnsurePointOnSelf 的说明），不喂鼠标事件、也不拿环境问题
               报 FAIL。config 的重置都在 AfDragChecks 内部，跳过时状态无副作用。 */
            if (EnsurePointOnSelf(w, in, "AF: Caps+左键拖动"))
                AfDragChecks(w, in, r0);

            /* ⑦ **拖出阈值**（AltSnap 同款 DragThreshold + DragOutThresholdPx）：
               最大化窗口按下即还原会把窗口缩小，所以点一下（手没动）**必须什么都不做**。
               阈值内的小位移也不动；拖过阈值才开始还原 + 跟随。 */
            RECT normRc;
            GetWindowRect(w, &normRc);          /* 最大化之前的普通位置：⑦-3 的落点判据 */
            ShowWindow(w, SW_MAXIMIZE);
            Pump(20);   /* 真最大化才有意义（会闪一下屏，压到最短） */
            CHECK(IsZoomed(w) != FALSE, "AF: 前置条件 —— 窗口已最大化");
            {
                RECT maxRc;
                GetWindowRect(w, &maxRc);
                POINT inMax = { maxRc.left + 60, maxRc.top + 40 };   /* 最大化窗口内一点 */

                /* ⑦-1 按下 + 直接抬起（点一下，手没动）-> 仍最大化 */
                Key(CLI_CAPS, TRUE); Pump(2);
                CHECK(MousePt(WM_LBUTTONDOWN, inMax) == 1,
                      "AF: 最大化窗口上按下 -> 仍接管（吞掉点击）");
                CHECK(MousePt(WM_LBUTTONUP, inMax) == 1,
                      "AF: 抬起也被吞（与按下配对）");
                Pump(40);
                CHECK(IsZoomed(w) != FALSE,
                      "AF: Caps+左键**点一下**不会把最大化窗口缩小");
                Key(CLI_CAPS, FALSE); Pump(2);

                /* ⑦-2 阈值内的小位移（+8px）-> 仍最大化、仍未还原 */
                Key(CLI_CAPS, TRUE); Pump(2);
                MousePt(WM_LBUTTONDOWN, inMax);
                /* 变量名别叫 small：rpcndr.h 里 small 是个类型(unsigned char)，
                   写 `POINT small` 会被当成“类型 + 类型”解析失败。 */
                POINT smallPt = { inMax.x + 8, inMax.y + 4 };
                MousePt(WM_MOUSEMOVE, smallPt);
                Pump(60);
                CHECK(IsZoomed(w) != FALSE,
                      "AF: 阈值内的小位移不还原（不缩窗口）");
                MousePt(WM_LBUTTONUP, smallPt);
                Pump(40);
                Key(CLI_CAPS, FALSE); Pump(2);

                /* ⑦-3 拖过阈值（+60px）-> 还原并跟随光标 */
                Key(CLI_CAPS, TRUE); Pump(2);
                MousePt(WM_LBUTTONDOWN, inMax);
                POINT big = { inMax.x + 60, inMax.y + 40 };
                MousePt(WM_MOUSEMOVE, big);
                BOOL restored = FALSE;
                RECT rr;
                for (int i = 0; i < 80 && !restored; i++) {
                    Pump(10);
                    restored = (IsZoomed(w) == FALSE);
                }
                CHECK(restored, "AF: 越过拖出阈值 -> 还原成普通窗口");
                GetWindowRect(w, &rr);
                CHECK(rr.left != maxRc.left || rr.top != maxRc.top,
                      "AF: 还原后位置随光标（不再占满整屏）");
                /* 落点的**精确**判据：还原回普通位置，且不被"拖出阈值"那段位移推走。
                   上面那条只排除"还占满整屏"，抓不到"停在屏幕角上"或"多跑 20~100px"
                   —— 这两个正是 drag.c 里 `org` 快照与"等 IsZoomed 就当还原落地"
                   两处缺陷各自的症状（后者在 CI 上把窗口放到了最大化矩形那一点）。 */
                CHECK(rr.left == normRc.left && rr.top == normRc.top,
                      "AF: 落点 = 最大化之前的普通位置（无阈值偏移、无屏幕角错位）");
                MousePt(WM_LBUTTONUP, big);
                Pump(60);
                Key(CLI_CAPS, FALSE); Pump(2);
            }

            /* ⑧ 全屏窗口：**不接管**（与 C+Q 共用 WinIsFullscreen 那条判据）。
               把窗口真的铺满整块显示器，然后在它上面按 Caps+左键 ——
               必须原样透传（返回 0）、不进入拖拽。
               这条与场景 AE 的全屏用例是一对：同一个谓词，两个调用方都得拦住，
               否则会出现"拖动不让动、C+Q 却去动"这种自相矛盾的行为。 */
            {
                MONITORINFO fmi;
                memset(&fmi, 0, sizeof(fmi));
                fmi.cbSize = sizeof(fmi);
                HMONITOR fhm = MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST);
                if (fhm && GetMonitorInfoW(fhm, &fmi)) {
                    ShowWindow(w, SW_RESTORE);
                    Pump(20);
                    SetWindowPos(w, NULL, fmi.rcMonitor.left, fmi.rcMonitor.top,
                                 (int)(fmi.rcMonitor.right - fmi.rcMonitor.left),
                                 (int)(fmi.rcMonitor.bottom - fmi.rcMonitor.top),
                                 SWP_NOZORDER | SWP_NOACTIVATE);
                    Pump(20);
                    CHECK(WinIsFullscreen(w) != FALSE,
                          "AF: 前置条件 —— 窗口已铺满整块显示器");
                    RECT fr0, fr1;
                    GetWindowRect(w, &fr0);
                    POINT inFs = { fr0.left + 40, fr0.top + 40 };
                    Key(CLI_CAPS, TRUE); Pump(2);
                    CHECK(MousePt(WM_LBUTTONDOWN, inFs) == 0,
                          "AF: 全屏窗口 -> 左键原样透传（不接管）");
                    CHECK(!DragActive(), "AF: 全屏窗口 -> 不进入拖拽");
                    /* 鼠标位移也不该让它动：透传之后走的是窗口自己的命中测试 */
                    POINT fs2 = { inFs.x + 120, inFs.y + 90 };
                    MousePt(WM_MOUSEMOVE, fs2);
                    Pump(120);
                    GetWindowRect(w, &fr1);
                    CHECK(EqualRect(&fr0, &fr1) != FALSE,
                          "AF: 全屏窗口 -> 拖不动（矩形一点没变）");
                    MousePt(WM_LBUTTONUP, fs2);
                    Pump(60);
                    Key(CLI_CAPS, FALSE); Pump(2);
                }
            }

            Key(CLI_CAPS, FALSE); Pump(2);
            DestroyWindow(w);
        }
    }

    /* ---- 场景AH：打开焦点程序所在文件夹（C+F4）----
       shell 那个调用本身**测不了**：它会真的弹出文件管理器窗口、还要等 explorer
       响应。所以只钉能离线断言的三件事：
         ① 接线：`F4` 接到这个动作，属性 = 单发 + 不吃选区 + 不发键（同 Q/W 那类表断言）；
         ② 取路径：给一个真实窗口，解出来的就是**本进程 exe 的全路径**（UWP 那条
            分支要有真 UWP 程序在前台才走得到，只能手工验）；
         ③ 失败路径：拿不到目标时必须**报原因**返回，而不是崩溃或假装成功。
       另：这里顺带守住"ConfigGetProcessName = 全路径的最后一段"—— 它刚被改成
       复用一个取全路径的 helper，名单匹配全靠这个名字（多出个目录就会静默失配）。 */
    {
        CHECK(ActOfVk(VK_F4) == ACT_OPENFOLDER,
              "AH: 触发键 F4 -> 打开所在文件夹动作");
        CHECK(ActOfVk(VK_F3) == ACT_NONE && ActOfVk(VK_OEM_5) == ACT_NONE,
              "AH: 旧绑定（F3 / `\\`）已释放，不留第二个触发键");
        CHECK(ActHasFlag(ACT_OPENFOLDER, ACTF_OPENFOLDER) &&
              ActHasFlag(ACT_OPENFOLDER, ACTF_SINGLE_SHOT) &&
              ActHasFlag(ACT_OPENFOLDER, ACTF_NO_SHIFT),
              "AH: 属性 = 由 folder 执行 + 单发 + 不吃选区修饰");
        CHECK(ActOutVk(ACT_OPENFOLDER) == 0, "AH: 该动作不发任何键");

        WCHAR want[PROC_PATH_MAX];
        DWORD wn = GetModuleFileNameW(NULL, want, PROC_PATH_MAX);
        CHECK(wn > 0 && wn < PROC_PATH_MAX, "AH: 前置条件 —— 取到本进程 exe 路径");

        WNDCLASSW wcF = {0};
        wcF.lpfnWndProc = DefWindowProcW;
        wcF.hInstance = GetModuleHandleW(NULL);
        wcF.lpszClassName = L"CapsEnhanceFolderProbe";
        RegisterClassW(&wcF);
        /* 槽位 2：位置/尺寸不进入断言（只验取进程路径），放左上角不打扰用户 */
        RECT frc;
        TstCornerRect(200, 120, 2, &frc);
        HWND w = CreateWindowW(L"CapsEnhanceFolderProbe", L"CapsEnhance 测试 - folder",
                               WS_OVERLAPPEDWINDOW,
                               frc.left, frc.top, 200, 120,
                               NULL, NULL, GetModuleHandleW(NULL), NULL);
        CHECK(w != NULL, "AH: 测试窗口创建成功");
        if (w) {
            WCHAR got[PROC_PATH_MAX];
            got[0] = 0;
            /* err 传 NULL：顺带守住"可以不关心原因"这条调用契约 */
            CHECK(FolderProcessPathOf(w, got, PROC_PATH_MAX, NULL) != FALSE,
                  "AH: 普通窗口 -> 取到进程全路径");
            CHECK(wcsstr(got, L":\\") != NULL, "AH: 解出来是**全路径**而不是文件名");
            CHECK(_wcsicmp(got, want) == 0,
                  "AH: 解出来的就是本进程的 exe 全路径");

            WCHAR name[CFG_NAME_MAX];
            name[0] = 0;
            CHECK(ConfigGetProcessName(w, name, CFG_NAME_MAX) != FALSE,
                  "AH: 取进程名（不含目录）成功");
            const WCHAR* slash = wcsrchr(want, L'\\');
            CHECK(slash && _wcsicmp(name, slash + 1) == 0,
                  "AH: 进程名 = 全路径的最后一段");
            CHECK(wcschr(name, L'\\') == NULL, "AH: 进程名里不许出现目录分隔符");
            CHECK(ConfigGetProcessPath(w, got, PROC_PATH_MAX) != FALSE &&
                  _wcsicmp(got, want) == 0,
                  "AH: 按窗口取全路径与按 PID 取走的是同一条路（去重后仍一致）");

            DestroyWindow(w);
        }

        /* 失败路径：没有窗口就没有路径 —— 必须是"带原因地失败" */
        {
            WCHAR got[PROC_PATH_MAX];
            got[0] = L'x';                       /* 先弄脏：失败时必须被清空 */
            int err = 0;
            CHECK(FolderProcessPathOf(NULL, got, PROC_PATH_MAX, &err) == FALSE,
                  "AH: 无目标窗口 -> 取路径失败（不崩溃、不假装成功）");
            CHECK(err == FOLDER_ERR_NOPATH, "AH: 失败原因 = 拿不到进程路径");
            CHECK(got[0] == 0, "AH: 失败时输出被清空（不留上一次的残留）");
        }
    }

    /* ---- 场景AI：按键帮助（C+F1，窗口在独立 exe 里）----
       帮助窗口是另一个进程、而且"只能按住才显示"，它的像素测不了。能离线钉住的
       是两件容易在以后改坏的事：
         ① 接线与寿命语义：F1 接到帮助动作；按下请求显示、抬起请求隐藏、
            **松开 Caps 也请求隐藏**（窗口的寿命 = 这个和弦，不是"点一下常亮"）；
         ② **键位表与帮助图不会各说各话**：帮助 exe 直接 include 同一张
            keymap_table.h，这里遍历它断言"每条动作都有图上文案" —— 
            以后加动作忘了写 label，帮助图上就会出现一张空白键帽，这条会红。 */
    {
        CHECK(ActOfVk(VK_F1) == ACT_HELP, "AI: 触发键 F1 -> 按键帮助（帮助窗口）");
        CHECK(ActHasFlag(ACT_HELP, ACTF_HELP) &&
              ActHasFlag(ACT_HELP, ACTF_SINGLE_SHOT) &&
              ActHasFlag(ACT_HELP, ACTF_NO_SHIFT),
              "AI: 属性 = 由 help 处理 + 单发 + 不吃选区修饰");
        CHECK(ActOutVk(ACT_HELP) == 0, "AI: 该动作不发任何键（只是个窗口）");

        int noLabel = 0;
        for (int i = 0; i < ACT_N; i++)
            if (!kActions[i].label || !kActions[i].label[0]) noLabel++;
        CHECK(noLabel == 0, "AI: 键位表每条动作都有帮助图文案（不会出现空键帽）");

        ResetHelpRec();
        Sim(CLI_CAPS, TRUE);  Pump(20);
        Sim(VK_F1, TRUE);     Pump(20);
        CHECK(g_helpShow >= 1, "AI: 按下 C+F1 -> 请求显示帮助");
        Sim(VK_F1, FALSE);    Pump(20);
        CHECK(g_helpHide >= 1, "AI: 抬起 F1 -> 请求隐藏帮助");

        int hideBefore = g_helpHide;
        Sim(VK_F1, TRUE);     Pump(20);     /* 再按一次，F1 按着不放 */
        Sim(CLI_CAPS, FALSE); Pump(20);     /* 直接松开 Caps */
        CHECK(g_helpHide > hideBefore,
              "AI: 松开 Caps（F1 仍按着）-> 同样请求隐藏（寿命=和弦）");
        Sim(VK_F1, FALSE);    Pump(20);
        Drain();
    }

    /* ---- 场景AJ：窗口信息弹窗（C+F5，独立 exe）----
       与帮助窗口一样，弹窗本体是另一个进程，测不了像素与采集结果。能离线钉住
       的是接线与寿命：F5 只接到这一个动作、不发键、单发；按下请求一次拉起，
       抬起 / 松开 Caps 都**不重复**拉起（它的寿命与和弦无关，由用户关窗决定）。
       顺带守住 F12 仍然空着 —— 功能键串行里占用的是 F5，F12 这一格已经腾出。 */
    {
        CHECK(ActOfVk(VK_F5) == ACT_INFO, "AJ: 触发键 F5 -> 窗口信息动作");
        CHECK(ActOfVk(VK_F12) == ACT_NONE, "AJ: F12 未被占用（本次腾出）");
        CHECK(ActHasFlag(ACT_INFO, ACTF_INFO) &&
              ActHasFlag(ACT_INFO, ACTF_SINGLE_SHOT) &&
              ActHasFlag(ACT_INFO, ACTF_NO_SHIFT),
              "AJ: 属性 = 由 info 拉起独立 exe + 单发 + 不吃选区修饰");
        CHECK(ActOutVk(ACT_INFO) == 0, "AJ: 该动作不发任何键");

        ResetInfoRec();
        Sim(CLI_CAPS, TRUE);  Pump(20);
        Sim(VK_F5, TRUE);     Pump(20);
        CHECK(g_infoOpen == 1, "AJ: 按下 C+F5 -> 请求拉起/前置信息窗一次");
        Sim(VK_F5, FALSE);    Pump(20);
        CHECK(g_infoOpen == 1, "AJ: 抬起不重复拉起（寿命不与和弦绑定）");
        Sim(CLI_CAPS, FALSE); Pump(20);
        CHECK(g_infoOpen == 1, "AJ: 松开 Caps 不重复拉起");
        Sim(VK_F5, FALSE);    Pump(20);
        Drain();
    }

    /* ---- 场景AK：控件复制（Caps+C）----
       取词本体要真实的无障碍树 + 剪贴板 + 屏幕，离线测不了；能钉住的是接线
       语义（取词与浮层在桩里记账，见文件头的 TextGrabRun / ToastShow）：
         ① 'C' 原本是空的，现在只接到这一个动作；
         ② 属性 = 走 textgrab + 单发 + 不吃选区修饰 + 不发任何键；
         ③ 按下只开火一次，抬起与松开 Caps 都不重复 —— 不单发的话，长按
            Caps+C 会每 35ms 抢一次剪贴板并刷一次浮层；
         ④ 目标坐标必须是**按下那一刻**的光标：用户按下后手一抖，"取的是
            哪个字"就变了（main.c 的 PostAct 快照，见 ActJob.pt）。 */
    {
        CHECK(ActOfVk('C') == ACT_COPYTEXT, "AK: 触发键 C -> 控件复制动作");
        CHECK(ActHasFlag(ACT_COPYTEXT, ACTF_COPYTEXT) &&
              ActHasFlag(ACT_COPYTEXT, ACTF_SINGLE_SHOT) &&
              ActHasFlag(ACT_COPYTEXT, ACTF_NO_SHIFT),
              "AK: 属性 = 由 textgrab 执行 + 单发 + 不吃选区修饰");
        CHECK(ActOutVk(ACT_COPYTEXT) == 0, "AK: 该动作不发任何键");

        ResetGrabRec();
        SetCursorPos(321, 654);            /* 失败也不影响 ③④ 的其余判定 */
        POINT before;
        GetCursorPos(&before);

        Sim(CLI_CAPS, TRUE);  Pump(20);
        Sim('C', TRUE);       Pump(20);
        CHECK(g_grabRun == 1, "AK: 按下 Caps+C -> 取词一次");
        CHECK(g_grabPt.x == before.x && g_grabPt.y == before.y,
              "AK: 取词目标 = 按下那一刻的光标坐标（不是执行时现读）");

        Sim('C', FALSE);      Pump(20);
        CHECK(g_grabRun == 1, "AK: 抬起不重复取词");
        Sim(CLI_CAPS, FALSE); Pump(20);
        CHECK(g_grabRun == 1, "AK: 松开 Caps 不重复取词");
        Drain();
    }

    /* ---- 场景AL：纯文本粘贴（Caps+V）----
       粘贴本体要真剪贴板 + 真前台窗口 + 真注入，离线测不了；能钉住的是接线
       语义：
         ① 'V' 原本是空的（历史上的剪贴板历史动作已随整模块移除），现在只接这一个；
         ② 属性 = 走 plainpaste + 单发 + 不吃选区修饰 + 不走通用发键通道
            （它自己发粘贴键 Ctrl+V / Shift+Insert）；
         ③ 按下只粘一次，抬起与松开 Caps 都不重复 —— 不单发的话，长按 Caps+V
            会每 35ms 抢一次全局剪贴板；
         ④ 目标窗口必须是**按下那一刻**的前台窗口（main.c 的 PostAct 快照，
            见 ActJob.hwnd）：执行线程是异步的，粘错窗口比不粘更糟。 */
    {
        CHECK(ActOfVk('V') == ACT_PASTEPLAIN, "AM: 触发键 V -> 纯文本粘贴动作");
        CHECK(ActHasFlag(ACT_PASTEPLAIN, ACTF_PASTEPLAIN) &&
              ActHasFlag(ACT_PASTEPLAIN, ACTF_SINGLE_SHOT) &&
              ActHasFlag(ACT_PASTEPLAIN, ACTF_NO_SHIFT),
              "AM: 属性 = 由 plainpaste 执行 + 单发 + 不吃选区修饰");
        CHECK(ActOutVk(ACT_PASTEPLAIN) == 0, "AM: 粘贴键由自己发，不走通用发键通道");

        ResetPasteRec();
        HWND fg = GetForegroundWindow();
        Sim(CLI_CAPS, TRUE);  Pump(20);
        Sim('V', TRUE);       Pump(20);
        CHECK(g_pasteRun == 1, "AM: 按下 Caps+V -> 粘贴一次");
        CHECK(g_pasteHwnd == fg, "AM: 目标 = 按下那一刻的前台窗口（不是执行时现读）");

        Sim('V', FALSE);      Pump(20);
        CHECK(g_pasteRun == 1, "AM: 抬起不重复粘贴");
        Sim(CLI_CAPS, FALSE); Pump(20);
        CHECK(g_pasteRun == 1, "AM: 松开 Caps 不重复粘贴");
        Drain();
    }

    /* ---- 场景AQ：窗口大小记忆（Caps+D 还原 / Caps+Alt+D 保存）----
       动作本体在 winsize.c（DWM 测量 + SetWindowPos + 读写文件），离线测不了；
       这里钉住接线与"一个键两个用途"的语义：
         ① 'D' 只接这一个动作，单发、不吃选区、不发任何键；
         ② 普通 Caps+D -> save=FALSE；按住 Alt 再按 D -> save=TRUE；
         ③ 目标坐标必须是**按下那一刻**的光标（main.c 的 PostAct 快照，
            见 ActJob.pt）—— 执行线程是异步的，现读会指到别处；
         ④ 两条路径都不能把增强模式留在"按住"状态（ModeDown 残留会让下一次
            Caps+J 莫名补齐到 3 次）；
         ⑤ D 抢走之后，C+D+J 里的 J 仍照常单发一次左键。 */
    {
        CHECK(ActOfVk('D') == ACT_WINSIZE, "AQ: 触发键 D -> 窗口大小动作");
        CHECK(ActHasFlag(ACT_WINSIZE, ACTF_WINSIZE) &&
              ActHasFlag(ACT_WINSIZE, ACTF_SINGLE_SHOT) &&
              ActHasFlag(ACT_WINSIZE, ACTF_NO_SHIFT),
              "AQ: 属性 = 由 winsize 执行 + 单发 + 不吃选区修饰");
        CHECK(ActOutVk(ACT_WINSIZE) == 0, "AQ: 该动作不发任何键");
        CHECK(ActName(ACT_WINSIZE) && ActName(ACT_WINSIZE)[0] != 0,
              "AQ: 日志名非空");
        {
            const char* label = NULL;
            for (int i = 0; i < ACT_N; i++)
                if (kActions[i].act == ACT_WINSIZE) label = kActions[i].label;
            CHECK(label && label[0] != 0, "AQ: 帮助图上的文案非空");
        }

        /* ② 普通 Caps+D：还原（save=FALSE），坐标 = 按下那一刻的光标 */
        Reset();
        ResetWinSizeRec();
        SetCursorPos(432, 321);
        Pump(10);                 /* 让 SetCursorPos 落定再取 before（光标敏感用例的老坑） */
        POINT before;
        GetCursorPos(&before);

        Sim(CLI_CAPS, TRUE);  Pump(20);
        Sim('D', TRUE);       Pump(20);
        CHECK(g_winSizeRun == 1, "AQ: 按下 Caps+D -> 窗口大小动作一次");
        CHECK(g_winSizeSave == FALSE, "AQ: 普通模式 = 还原（save=FALSE）");
        CHECK(g_winSizePt.x == before.x && g_winSizePt.y == before.y,
              "AQ: 目标坐标 = 按下那一刻的光标（不是执行时现读）");
        CHECK(!ModeDown(MODE_ENHANCE), "AQ: 普通路径不残留增强模式");

        Sim('D', FALSE);      Pump(20);
        CHECK(g_winSizeRun == 1, "AQ: 抬起不重复");
        Sim(CLI_CAPS, FALSE); Pump(20);
        CHECK(g_winSizeRun == 1, "AQ: 松开 Caps 不重复");
        Drain();

        /* ③ 按住 Alt 再按 D：保存（save=TRUE） */
        Reset();
        ResetWinSizeRec();
        Sim(CLI_CAPS, TRUE);   Pump(20);
        KeyAlt(VK_LMENU, TRUE); Pump(20);
        CHECK(ModeDown(MODE_ENHANCE), "AQ: 按住 Alt -> 增强模式生效");
        Sim('D', TRUE);        Pump(20);
        CHECK(g_winSizeRun == 1 && g_winSizeSave == TRUE,
              "AQ: Caps+Alt+D -> 保存（save=TRUE）");

        Sim('D', FALSE);       Pump(20);
        KeyAlt(VK_LMENU, FALSE); Pump(20);
        Sim(CLI_CAPS, FALSE);  Pump(20);
        CHECK(!ModeDown(MODE_ENHANCE), "AQ: 松开 Alt/Caps 后增强模式无残留");
        Drain();

        /* ④ D 抢走之后，J 仍照常单发一次左键 */
        Reset();
        ResetWinSizeRec();
        Sim(CLI_CAPS, TRUE); Pump(20);
        Sim('D', TRUE);      Pump(20);
        Sim('J', TRUE);      Pump(20);
        Sim('J', FALSE);     Pump(20);
        Sim('D', FALSE);     Pump(20);
        END_SCENE();
        CHECK(g_winSizeRun == 1, "AQ: C+D 触发一次窗口大小");
        CHECK(CountVk(VK_LEFT) == 1, "AQ: C+D+J 仍然只发一次左键（D 不吞掉 J）");
    }

    /* ---- 场景AI3：系统音量（C+F6 静音 / F7 减 / F8 加）----
       三条都走普通"发键"通道（outVk = 多媒体键，由系统处理，与前台程序无关），
       真正的注入序列与 J/K 那些共用同一条路（场景A~F 已覆盖），而且真发会把
       跑测试这台机器的系统音量改掉 —— 所以这里只离线钉住两件容易改坏的语义：
         ① 接线：F6/F7/F8 各自接到哪个动作；
         ② 单发与否是**按动作**定的：静音是开关（重复 = 来回切），必须单发；
            音量加减是步进（长按重复 = 连续调，与真实音量键手感一致），必须
            **不**单发 —— 弄反了要么"按住 F6 静音乱跳"，要么"按住 F8 只加一格"。 */
    {
        CHECK(ActOfVk(VK_F6) == ACT_MUTE && ActOfVk(VK_F7) == ACT_VOLDOWN &&
              ActOfVk(VK_F8) == ACT_VOLUP,
              "AI3: 触发键 F6/F7/F8 -> 静音 / 音量减 / 音量加");
        CHECK(ActHasFlag(ACT_MUTE, ACTF_SINGLE_SHOT) &&
              ActHasFlag(ACT_MUTE, ACTF_NO_SHIFT) &&
              ActOutVk(ACT_MUTE) == VK_VOLUME_MUTE,
              "AI3: 静音 = 单发开关（绝不重复）+ 不吃选区 + 发 VK_VOLUME_MUTE");
        CHECK(!ActHasFlag(ACT_VOLDOWN, ACTF_SINGLE_SHOT) &&
              ActHasFlag(ACT_VOLDOWN, ACTF_NO_SHIFT) &&
              ActOutVk(ACT_VOLDOWN) == VK_VOLUME_DOWN,
              "AI3: 音量减 = 可重复（长按连续降）+ 不吃选区 + 发 VK_VOLUME_DOWN");
        CHECK(!ActHasFlag(ACT_VOLUP, ACTF_SINGLE_SHOT) &&
              ActHasFlag(ACT_VOLUP, ACTF_NO_SHIFT) &&
              ActOutVk(ACT_VOLUP) == VK_VOLUME_UP,
              "AI3: 音量加 = 可重复（长按连续升）+ 不吃选区 + 发 VK_VOLUME_UP");
    }

    /* ---- 场景AI4：翻页（C+- = PgUp / C+= = PgDn）----
       与 Home/End 同类：普通"发键"通道、可长按重复、选区模式生效时带 Shift
       （编辑器里 Shift+PgUp/PgDn = 整页选择）。注入序列与 J/K 共用一条路，
       这里只钉接线与属性语义。 */
    {
        CHECK(ActOfVk(VK_OEM_MINUS) == ACT_PGUP && ActOfVk(VK_OEM_PLUS) == ACT_PGDOWN,
              "AI4: 触发键 - / = -> 上翻页 / 下翻页");
        CHECK(ActOutVk(ACT_PGUP) == VK_PRIOR && ActOutVk(ACT_PGDOWN) == VK_NEXT,
              "AI4: 目标键 = VK_PRIOR / VK_NEXT");
        CHECK(!ActHasFlag(ACT_PGUP, ACTF_SINGLE_SHOT) &&
              !ActHasFlag(ACT_PGUP, ACTF_NO_SHIFT) &&
              !ActHasFlag(ACT_PGDOWN, ACTF_SINGLE_SHOT) &&
              !ActHasFlag(ACT_PGDOWN, ACTF_NO_SHIFT),
              "AI4: 两条都可长按重复、都吃选区修饰（与 Home/End 一致）");
    }

    /* ---- 场景AI5：Hyper 透传（HyperPassthrough，默认关）----
       **懒按下**：按住 C 期间三键（RWin+RCtrl+RShift，不含 Alt）不按，只有
       按下未映射键的那一刻才按、最后一个这类键抬起就抬；物理键一律被吞掉，
       由我们按顺序重放 [三键↓ 键↓] / [键↑ 三键↑]（见 send.c 的
       SendHyperKeyDown）。这样滚轮/鼠标/持续滚动期间三键根本不按，也就没有
       "抬起来再按回去"的抖动。
       测试直驱钩子过程；CAP_TEST 下真注入是空实现（既不往测试机注入修饰键，
       也不注入重放的主键），但状态机照走。真机的注入序列（三键 down/up +
       掩码键防开始菜单）属于 OS 行为，test/hyperprobe*.cpp 已单独验证过。
       这里离线钉住 hook 侧与状态机的语义：
         ① 和弦期间**不按三键**（这是"滚滚轮不再抖"的根据）；
         ② 按下未映射键 -> 吞掉物理键 + 三键按下；最后一个键抬起 -> 三键跟着抬；
         ③ 多个键同时按着时按引用计数、自动重复不重复 arm；
         ④ 修饰键始终吞（不透传）；
         ⑤ **跨线程嵌套**：三条注入车道（动作 / 滚轮 / 持续滚动）的
            Suspend/Resume 会交叉，顺序必须无关 —— 旧实现用"was 旗标 + 全局
            depth"配对，交叉时会丢按回（三键永久悬空、透传失效，要松手重按
            C），这条就是它的回归；
         ⑥ 松开 Caps 时仍按着的 Hyper 键要补抬起（否则目标永远认为它按着）；
         ⑦ 透传算"和弦做过事"：之后松手不得触发单击 Caps 切输入法。 */
    {
        CfgSetInt(CFG_HYPER_PASSTHROUGH, 1);
        Sim(CLI_CAPS, TRUE);  Pump(20);
        CHECK(!SendHyperLive() && !SendHyperTestHeld(),
              "AI5: 和弦期间不按三键（懒按下：滚轮/鼠标不再带修饰键）");

        /* ② 未映射键：物理事件必须吞掉（放行就会抢在三键之前到达目标） */
        LRESULT r1 = Sim('G', TRUE);
        CHECK(r1 == 1, "AI5: 未映射键的物理事件被吞（由我们按序重放）");
        CHECK(SendHyperTestHeld() && SendHyperLive(), "AI5: 按下未映射键 -> 三键按下");

        /* ③ 自动重复：同一个键的重复 down 不再 arm，但也不能漏出去 */
        LRESULT r2 = Sim('G', TRUE);
        CHECK(r2 == 1 && SendHyperTestHeld(), "AI5: 自动重复被吞、三键保持按下");

        /* 两个键同时按着：先松一个，三键不能跟着抬 */
        Sim('H', TRUE);
        Sim('G', FALSE);
        CHECK(SendHyperTestHeld(), "AI5: 还有一个 Hyper 键按着 -> 三键不抬");
        Sim('H', FALSE);
        CHECK(!SendHyperTestHeld() && !SendHyperLive(),
              "AI5: 最后一个 Hyper 键抬起 -> 三键跟着抬");

        /* ④ 修饰键始终吞（不透传） */
        LRESULT r3 = Sim(VK_RCONTROL, TRUE);
        CHECK(r3 == 1, "AI5: 修饰键始终吞（不透传）");
        Sim(VK_RCONTROL, FALSE); Pump(2);

        /* 没有 Hyper 键按着时挂起是**空操作**：滚轮手势/持续滚动会在整段期间
           挂起（act.c），三键本来就没按，不能因此把 arm 锁死 —— 否则"一边滚
           一边按 Hyper 键"会被白白吞掉。 */
        SendHyperSuspend();
        LRESULT r5 = Sim('G', TRUE);
        CHECK(r5 == 1 && SendHyperTestHeld(),
              "AI5: 没有 Hyper 键按着时挂起不阻塞 arm（滚轮期间照样能按 Hyper 键）");
        SendHyperResume();                   /* 空挂起的配对 Resume 不得改动状态 */
        CHECK(SendHyperTestHeld(), "AI5: 空挂起的 Resume 不影响已 arm 的状态");
        Sim('G', FALSE);
        CHECK(!SendHyperTestHeld(), "AI5: 抬起后三键跟着抬");

        /* ⑤ 交叉的 Suspend/Resume。顺序刻意排成旧实现会丢掉"按回"的那一种：
           第二条 Suspend 看到键已抬起（旧实现里它的 was=0），两条 Resume
           谁先谁后都不该让三键悬空。 */
        Sim('G', TRUE);
        CHECK(SendHyperTestHeld(), "AI5: 重新按下未映射键 -> 三键再次按下");
        SendHyperSuspend();                  /* 车道A：摘三键 */
        CHECK(!SendHyperTestHeld() && !SendHyperLive(),
              "AI5: 突发期间三键被摘（注入的 ← 才不会变成 Win+←）");
        SendHyperSuspend();                  /* 车道B：看到键已抬起，不再摘 */
        SendHyperResume();                   /* 车道B 先收尾：还有一条在发键，不能按回 */
        CHECK(!SendHyperTestHeld(), "AI5: 还有突发在发键时不得按回");
        SendHyperResume();                   /* 车道A 收尾：全部结束 -> 按回 */
        CHECK(SendHyperTestHeld() && SendHyperLive(),
              "AI5: 交叉 Suspend/Resume 后三键必须按回（旧实现会永久悬空）");
        /* 多调一次 Resume 不能把计数打成负数（否则之后再也按不回去） */
        SendHyperResume();
        CHECK(SendHyperTestHeld(), "AI5: 多余的 Resume 不破坏状态");

        /* ⑥ 按住 Hyper 键的同时松开 Caps：合成的 G↓ 必须补抬起 */
        int imeCaps = g_imeReq[IME_KEY_CAPS];   /* 单击切输入法的请求计数（场景AG 的桩） */
        Sim(CLI_CAPS, FALSE); Pump(20);
        CHECK(!SendHyperTestHeld(), "AI5: 松开 Caps -> 仍按着的 Hyper 键被补抬起");
        CHECK(g_imeReq[IME_KEY_CAPS] == imeCaps,
              "AI5: 透传算动作 -> 松手不触发单击 Caps 切输入法");
        Sim('G', FALSE); Pump(2);            /* 迟到的物理抬起：和弦外，不能再动三键 */
        CHECK(!SendHyperTestHeld(), "AI5: 迟到的物理抬起不影响状态");

        /* 关闭后：未映射键回到"吞"的既有承诺（也不按三键）。
           （和弦外普通键本来就该放行 —— 那是正常打字，不是透传。） */
        CfgSetInt(CFG_HYPER_PASSTHROUGH, 0);
        Sim(CLI_CAPS, TRUE);  Pump(20);
        LRESULT r4 = Sim('G', TRUE);
        CHECK(r4 == 1, "AI5: 功能关闭后新和弦未映射键照常吞");
        CHECK(!SendHyperTestHeld(), "AI5: 功能关闭时不按三键");
        Sim('G', FALSE); Pump(2);
        Sim(CLI_CAPS, FALSE); Pump(20);
        Drain();
    }

    /* ---- 场景AJ：记录日志结束的通知**可点击**（点了打开并选中那份日志）----
       这条链路的末端（真的弹出文件管理器）与打开文件夹那条一样测不了，能离线钉住的
       是几件容易在以后改坏的事：
         ① **接线**：托盘回调认出 NIN_BALLOONUSERCLICK 并去开那个路径，**不**顺手弹
            托盘菜单（"点通知却跳出菜单"是最容易犯的错）；反过来，点图标必须**照旧**
            弹菜单 —— 只钉前一半的话，把菜单整个关掉也能蒙过。
         ② **一次点击只生效一次**：同一条气泡重复点不该重复开，更不该在路径被下一次
            记录覆盖之后还留着旧目标。
         ③ 路径 -> shell 操作对象的规则（`FolderResolveTarget`）：文件要**选中它**；
            文件不在（记录期间日志刚被轮转过就可能不在）就得退回**目录**；目录不能带
            尾部分隔符（`C:\dir\` 这种形式 SHParseDisplayName 解析不出 PIDL）。
         ④ 发出气泡的调用点：日志结束那条必须**把 g_logPath 交出去**（它才是可点的
            那条），别的提示类气泡不许带目标。 */
    {
        WCHAR tmpDir[MAX_PATH], logF[MAX_PATH], gone[MAX_PATH];
        tmpDir[0] = logF[0] = gone[0] = 0;
        GetTempPathW(MAX_PATH, tmpDir);
        {   /* 去掉 GetTempPath 一定会带的尾部分隔符：留着的话"退回目录"那条会解出
               `...\Temp\`，把尾斜杠判定和 `C:\dir\` 那条混在一起，说不清测的是哪个。 */
            size_t n = wcslen(tmpDir);
            while (n > 0 && (tmpDir[n - 1] == L'\\' || tmpDir[n - 1] == L'/'))
                tmpDir[--n] = 0;
        }
        _snwprintf_s(logF, MAX_PATH, _TRUNCATE, L"%s\\CapsEnhanceClickProbe.log", tmpDir);
        _snwprintf_s(gone, MAX_PATH, _TRUNCATE,
                     L"%s\\CapsEnhanceClickProbe__absent__.log", tmpDir);
        DeleteFileW(gone);                       /* 前置：它必须真的不存在 */
        FILE* fp = NULL;
        if (_wfopen_s(&fp, logF, L"wb") == 0 && fp) { fputs("x", fp); fclose(fp); }
        CHECK(GetFileAttributesW(logF) != INVALID_FILE_ATTRIBUTES,
              "AJ: 前置条件 —— 造出一个真实的日志文件");

        /* ③ 路径解析规则（纯函数，不碰 shell、不碰线程） */
        {
            WCHAR out[PROC_PATH_MAX]; BOOL dirOnly = FALSE;
            CHECK(FolderResolveTarget(logF, out, PROC_PATH_MAX, &dirOnly) != FALSE &&
                  !dirOnly && _wcsicmp(out, logF) == 0,
                  "AJ: 文件在 -> 原样返回（要选中的就是它）");

            CHECK(FolderResolveTarget(gone, out, PROC_PATH_MAX, &dirOnly) != FALSE &&
                  dirOnly && _wcsicmp(out, tmpDir) == 0,
                  "AJ: 文件不在 -> 退回它所在的目录（至少把文件夹打开）");
            CHECK(out[0] && out[wcslen(out) - 1] != L'\\',
                  "AJ: 退回来的目录不带尾部分隔符（tmpDir 本就去过尾斜杠）");

            CHECK(FolderResolveTarget(tmpDir, out, PROC_PATH_MAX, &dirOnly) != FALSE &&
                  dirOnly && out[wcslen(out) - 1] != L'\\',
                  "AJ: 给的就是目录 -> 仍在（去掉尾部分隔符）");
            CHECK(FolderResolveTarget(NULL, out, PROC_PATH_MAX, &dirOnly) == FALSE,
                  "AJ: 空路径 -> 失败（不崩、不假装成功）");
            CHECK(FolderResolveTarget(L"", out, PROC_PATH_MAX, &dirOnly) == FALSE,
                  "AJ: 空字符串 -> 失败");
            CHECK(FolderResolveTarget(L"no_dir_here.log", out, PROC_PATH_MAX, &dirOnly) == FALSE,
                  "AJ: 只有文件名、没有目录 -> 失败（没有「所在文件夹」可开）");
        }

        /* ④ 接线：真的走一遍"开始记录 -> 结束记录"，看发出的那条气泡记了什么 */
        {
            CHECK(g_balloonPath[0] == 0, "AJ: 前置条件 —— 初始没有可点击的目标");

            Key(CLI_CAPS, TRUE); Pump(5);
            Sim(VK_OEM_3, TRUE); Pump(30);          /* C+` 开始记录 */
            Sim(VK_OEM_3, FALSE); Pump(10);
            CHECK(g_recording.load(), "AJ: 前置条件 —— 已进入记录模式");
            CHECK(g_balloonPath[0] == 0,
                  "AJ: 开始记录那条气泡不可点（它是隐私提示，没有「所在位置」可开）");

            Sim(VK_OEM_3, TRUE); Pump(30);          /* C+` 结束记录 */
            Sim(VK_OEM_3, FALSE); Pump(10);
            Key(CLI_CAPS, FALSE); Pump(10);
            CHECK(!g_recording.load(), "AJ: 前置条件 —— 已退出记录模式");
            CHECK(g_balloonPath[0] != 0 && _wcsicmp(g_balloonPath, g_logPath) == 0,
                  "AJ: 结束记录的气泡记下了日志文件路径（这条才是可点的）");
        }

        /* ①② 点击：认出 NIN_BALLOONUSERCLICK，且不弹托盘菜单、只生效一次 */
        {
            BOOL wasOpen = g_menuOpen;
            TrayClick(NIN_BALLOONUSERCLICK);
            Pump(30);
            CHECK(g_balloonPath[0] == 0,
                  "AJ: 点击后目标被清掉（一次点击只生效一次）");
            CHECK(g_menuOpen == wasOpen,
                  "AJ: 点气泡 -> 不弹托盘菜单（点通知跳出菜单是错的行为）");

            TrayClick(NIN_BALLOONUSERCLICK);        /* 同一条气泡再点一次 */
            Pump(30);
            CHECK(g_menuOpen == wasOpen, "AJ: 同一条气泡重复点 -> 不重复动作");
        }

        /* ① 点图标必须**仍然**弹菜单（与上一条是相反方向） */
        {
            BOOL wasOpen = g_menuOpen;
            TrayClick(WM_RBUTTONUP);
            BOOL fired = FALSE;
            for (int i = 0; i < 40 && !fired; i++) {   /* 最多等 400ms */
                Pump(10);
                fired = (g_menuOpen != wasOpen);
            }
            CHECK(fired, "AJ: 点图标（右键抬起）-> 仍然弹托盘菜单");
        }

        DeleteFileW(logF);
    }

    /* ---- 场景AK：补发的格子**真的落到目标窗口**了吗（端到端落点） ----
       场景Q只证明了"我们调了 SendInput、注入计数钩子看到 N 格"。它证明不了
       终点：那几格有没有真的派发到目标窗口、有没有被系统合并、有没有在目标
       侧丢掉。而"按住 Caps 滚轮有时候不加速"恰恰是**终点侧**的现象 ——
       CapsEnhance 的记录日志只能看到前半段（钩子收到了什么、投递了什么）。

       做法：起 obj\test\wheelprobe.exe 当目标窗口（它自己置顶并把光标挪到窗口
       中心，于是"悬停滚动"也落在它身上），直驱钩子伪造"Caps 按下 + 一格
       物理滚轮"。伪造的那一格不会真的产生，所以目标只会收到我们补发的
       mul-1 格 —— 断言**净滚动量** = (mul-1)*120。
       断言 delta 合计而不是条数：3 格被系统合并成 1 条 delta=360 是合法
       行为（见 send.c 顶部"不要改成一个事件塞 delta=N"那段实测），合计不变。
       实测到的条数打出来给人看 —— 合并与否是有价值的观测，不是断言。
       探针 exe 不在（没编过）就跳过：假红比不测更贵。 */
    {
        WCHAR cwd[MAX_PATH] = L"", probeExe[MAX_PATH] = L"", outFile[MAX_PATH] = L"";
        GetCurrentDirectoryW(MAX_PATH, cwd);
        /* 诊断工具一律落 obj\test\（bin\ 只放四个发布 exe，见 docs\DEVELOPMENT.md） */
        _snwprintf_s(probeExe, MAX_PATH, _TRUNCATE, L"%s\\obj\\test\\wheelprobe.exe", cwd);
        _snwprintf_s(outFile,  MAX_PATH, _TRUNCATE, L"%s\\obj\\test\\wheelprobe.out", cwd);

        if (GetFileAttributesW(probeExe) == INVALID_FILE_ATTRIBUTES) {
            printf("  [SKIP] AK: 目标侧探针不在（先跑 test\\build_wheelprobe.bat）\n");
        } else {
            /* 探针自己会置前并把光标收进它的窗口；这里先把焦点/光标从开发者那边
               收进沙盒，拉起探针后再由它接管 —— 双保险，注入前不会停在外人窗口上。 */
            TstSandboxWheelPad();
            DeleteFileW(outFile);

            WCHAR cmd[MAX_PATH * 2];
            _snwprintf_s(cmd, MAX_PATH * 2, _TRUNCATE,
                         L"\"%s\" --out \"%s\" --auto-close 8000", probeExe, outFile);
            STARTUPINFOW si; PROCESS_INFORMATION pi;
            memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
            memset(&pi, 0, sizeof(pi));
            BOOL started = CreateProcessW(NULL, cmd, NULL, NULL, FALSE,
                                          CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
            if (started) g_probeProc = pi.hProcess;

            /* 等它建窗：边等边泵（Sleep 期间本进程不在等消息状态，钩子会被跳过） */
            HWND probeWnd = NULL;
            for (int i = 0; i < 60 && started; i++) {
                probeWnd = FindWindowW(L"CapsEnhanceWheelProbe", NULL);
                if (probeWnd) break;
                Pump(50);
            }
            CHECK(started && probeWnd != NULL, "AK: 前置条件 —— 目标侧探针窗口起来了");

            if (started && probeWnd) {
                POINT oldPt;
                GetCursorPos(&oldPt);
                RECT r;
                GetWindowRect(probeWnd, &r);
                SetCursorPos((r.left + r.right) / 2, (r.top + r.bottom) / 2);
                SetForegroundWindow(probeWnd);
                Pump(200);                 /* 让"光标已压在探针窗口上"稳定下来 */

                Reset();
                ResetWheelRec();
                int wmul = CfgInt(CFG_WHEEL_SCROLL_MUL);
                CHECK(wmul >= 2, "AK: 前置条件 —— WheelScrollMul >= 2（否则根本没有补发）");

                Key(CLI_CAPS, TRUE); Pump(30);   /* 伪造 Caps 按下 -> g_cMod = TRUE */
                Wheel(120, 0);                   /* 伪造一格物理滚轮（这一格不会真的产生） */
                Pump(400); Drain();

                int want = SendWheelExtraCount(wmul);
                CHECK(g_wheelInj == want,
                      "AK: 本进程确实补发了 mul-1 格（注入计数钩子）");

                /* 收尾：抬起 Caps、让探针关窗写文件 */
                Key(CLI_CAPS, FALSE); Pump(50); Drain();
                PostMessageW(probeWnd, WM_CLOSE, 0, 0);
                DWORD probeCode = 0;
                WaitForSingleObject(pi.hProcess, 5000);
                GetExitCodeProcess(pi.hProcess, &probeCode);
                if (probeCode == TST_ABORT_EXIT) {
                    /* 探针那边按了 Esc（退出码 3）：用户中止，不是断言失败 */
                    g_probeProc = NULL;
                    CloseHandle(pi.hProcess);
                    CloseHandle(pi.hThread);
                    DeleteFileW(outFile);
                    TstSandboxClose();
                    printf("[ABORT] 已中止\n");
                    fflush(stdout);
                    exit(TST_ABORT_EXIT);
                }
                TerminateProcess(pi.hProcess, 0);   /* 兜底：绝不留后台进程 */
                g_probeProc = NULL;
                SetCursorPos(oldPt.x, oldPt.y);

                int msgCount = -1, msgSum = 0, hkInj = -1, hkPhys = -1, hookOn = -1;
                FILE* fp = NULL;
                if (_wfopen_s(&fp, outFile, L"rb") == 0 && fp) {
                    char line[512];
                    while (fgets(line, sizeof(line), fp)) {
                        int c = 0, s = 0;
                        if (sscanf_s(line, "本窗口 纵条数=%d 纵delta合计=%d", &c, &s) == 2) {
                            msgCount = c; msgSum = s;
                        }
                        if (sscanf_s(line, "物理滚轮(钩子) 纵条数=%d", &c) == 1) hkPhys = c;
                        if (sscanf_s(line, "注入滚轮(钩子) 纵条数=%d 纵delta合计=%d", &c, &s) == 2) {
                            hkInj = c;
                        }
                        if (strstr(line, "钩子=已安装")) hookOn = 1;
                        else if (strstr(line, "钩子=未安装")) hookOn = 0;
                    }
                    fclose(fp);
                }
                CHECK(msgCount >= 0, "AK: 探针写出了汇总（窗口侧计数可读）");
                CHECK(msgSum == want * 120,
                      "AK: 补发的格子真的落到了目标窗口（delta 合计 = (mul-1)*120）");
                printf("        (探针实测：目标窗口收到 %d 条、delta 合计 %d；"
                       "探针钩子 %s，见物理 %d 格 / 注入 %d 格；期望注入 %d 格)\n",
                       msgCount, msgSum,
                       hookOn == 1 ? "已装" : (hookOn == 0 ? "未装" : "未知"),
                       hkPhys, hkInj, want);
            }

            if (started) {
                CloseHandle(pi.hProcess);
                CloseHandle(pi.hThread);
            }
            DeleteFileW(outFile);
        }
    }

    /* ---- 场景AL：窗口置顶（C+T，逻辑与边框对齐 PowerToys 的 AlwaysOnTop）----
       边框画在另一条线程上、还要真的动系统窗口，像素与 topmost 位测不了。
       能离线钉住的三件事：
         ① 接线与语义：T 接到置顶动作，属性 = 单发（翻转）+ 不吃选区 + 不发键；
         ② 几何：边框窗矩形 = 目标矩形四边各外扩 thickness（纯函数，多显示器
            与 DPI 都只是喂不同的数进来）；
         ③ 圆角：DWM 角偏好 -> 半径的映射与 PowerToys 的 WindowCornerUtils 同表
            —— 尤其"拿不到偏好（Win10）就是直角"这条，最容易被以后顺手改成 8。 */
    {
        CHECK(ActOfVk('T') == ACT_PIN, "AL: 触发键 T -> 窗口置顶动作");
        CHECK(ActHasFlag(ACT_PIN, ACTF_PIN) &&
              ActHasFlag(ACT_PIN, ACTF_SINGLE_SHOT) &&
              ActHasFlag(ACT_PIN, ACTF_NO_SHIFT),
              "AL: 属性 = 由 pin 执行 + 单发 + 不吃选区修饰");
        CHECK(ActOutVk(ACT_PIN) == 0, "AL: 该动作不发任何键（只改窗口层级）");

        RECT target = { 100, 200, 500, 400 };
        RECT frame;
        memset(&frame, 0, sizeof(frame));
        CHECK(PinFrameRect(&target, 4, &frame) != FALSE, "AL: 算得出边框窗矩形");
        CHECK(frame.left == 96 && frame.top == 196 &&
              frame.right == 504 && frame.bottom == 404,
              "AL: 四边各外扩 thickness（左/上减，右/下加）");
        CHECK(PinFrameRect(&target, 0, &frame) != FALSE && EqualRect(&frame, &target),
              "AL: thickness = 0 时与目标矩形完全重合");
        CHECK(PinFrameRect(NULL, 4, &frame) == FALSE,
              "AL: 空指针返回失败（不写坏调用方的结构）");

        CHECK(PinCornerRadiusFor(2) == 8, "AL: DWMWCP_ROUND -> 8");
        CHECK(PinCornerRadiusFor(3) == 4, "AL: DWMWCP_ROUNDSMALL -> 4");
        CHECK(PinCornerRadiusFor(0) == 8, "AL: DWMWCP_DEFAULT -> 8");
        CHECK(PinCornerRadiusFor(1) == 0, "AL: DONOTROUND -> 直角");
        CHECK(PinCornerRadiusFor(-1) == 0, "AL: 拿不到角偏好（Win10）-> 直角");
    }

    /* ---- 场景AN：记录的**第二个入口**（托盘菜单）与"前情" ----
       为什么单独钉住这条路：托盘菜单是钩子失效时**唯一还能用**的记录入口
       （见 main.c 的 RecToggle）。它一旦退化成"只有 C+` 才走的那一段"的复制品，
       失效现场就再次没有日志 —— 而这正是加它的理由。
       菜单本身的 TrackPopupMenu 在测试里是桩（见文件头），所以这里直接调菜单项
       背后那个函数：RecToggle(REC_SRC_TRAY)。 */
    {
        if (g_state.paused) ApplyPauseState();      /* 前置：暂停态下钩子整段不介入 */
        if (g_recording.load()) RecToggle(REC_SRC_CHORD);
        g_balloonPath[0] = 0;

        /* 前情：先塞一条独一无二的标记，看它会不出现记录开头 */
        RecHistAdd("AN 前情标记");

        RecToggle(REC_SRC_TRAY);
        CHECK(g_recording.load(), "AN: 托盘菜单能开始记录（这条路不经过键盘钩子）");
        WCHAR firstLog[MAX_PATH];
        wcscpy_s(firstLog, MAX_PATH, g_logPath);
        CHECK(firstLog[0] != 0, "AN: 开记录时给出了本次日志的绝对路径");
        CHECK(LogHasIn(firstLog, "REC START（托盘菜单）"),
              "AN: 开头写清记录是由哪个入口开的");
        CHECK(LogHasIn(firstLog, "跳过焦点探测"),
              "AN: 从托盘开记录时不做焦点探测（此刻前台是菜单自己）");
        CHECK(LogHasIn(firstLog, "状态: 暂停="), "AN: 开场快照写了当时的运行状态");
        CHECK(LogHasIn(firstLog, "AN 前情标记"),
              "AN: 记录开头带上了「开启之前」的事件（失效往往发生在开记录之前）");
        CHECK(g_balloonPath[0] == 0,
              "AN: 开始记录的气泡不可点（隐私提示，没有可打开的「所在位置」）");

        /* 记录期间按 Caps：必须留下"钩子收到了它、并且接管了"的证据。
           没有这一行时，日志里"按了没反应"与"根本没按"看起来完全一样。 */
        Key(CLI_CAPS, TRUE); Pump(10);
        Key(CLI_CAPS, FALSE); Pump(10);
        CHECK(LogHasIn(firstLog, "Caps 按下：介入和弦"),
              "AN: 记录期间按 Caps 会留下「钩子收到了」的证据");

        RecToggle(REC_SRC_TRAY);
        CHECK(!g_recording.load(), "AN: 同一个入口能结束记录");
        CHECK(LogHasIn(firstLog, "REC END"), "AN: 结束行落在同一份日志里");
        CHECK(g_balloonPath[0] != 0 && _wcsicmp(g_balloonPath, firstLog) == 0,
              "AN: 结束气泡的目标就是这份日志（与 C+` 那条一致）");

        /* 环形缓冲：灌满之后只保留最近 REC_HIST_MAX 条，最新的一定在、最老的被挤掉 */
        for (int i = 0; i < REC_HIST_MAX + 20; i++) RecHistAdd("AN 灌满 %d", i);
        RecHistAdd("AN 最新标记");
        RecToggle(REC_SRC_TRAY);
        WCHAR secondLog[MAX_PATH];
        wcscpy_s(secondLog, MAX_PATH, g_logPath);
        CHECK(LogHasIn(secondLog, "AN 最新标记"), "AN: 灌满之后仍在缓冲里的最新一条被写出");
        CHECK(LogHasIn(secondLog, "开启记录之前的最近 96 条事件"),
              "AN: 前情条数被封顶（96 条），不会越写越长");
        CHECK(!LogHasIn(secondLog, "AN 灌满 0"), "AN: 最老的条目已被环形缓冲挤掉");
        RecToggle(REC_SRC_TRAY);
        CHECK(!g_recording.load(), "AN: 收尾 —— 记录已关闭");

        /* 日志格式化：宽字符串必须转 UTF-8 再用 %s —— 用 %S/%ls 时 CRT 的窄字符
           转换（默认 "C" locale 只认 ASCII）会把整行清空，告警就只剩一个 "!! "。 */
        {
            char u8[64];
            W2U8(L"中文（括号）", u8, sizeof(u8));
            CHECK(u8[0] != 0 && strstr(u8, "（") != NULL,
                  "AN: 宽字符串转 UTF-8 不丢非 ASCII（告警行不会变成空的）");

            char fgn[64];
            FgProcTextA(NULL, fgn, sizeof(fgn));
            CHECK(strstr(fgn, "没有前台窗口") != NULL, "AN: 前台进程描述有兜底文案");
        }

        /* 超长行：缓冲区 192 字节时代实测整行被清空（日志里只剩一个时间戳）。
           现在必须"截断但保留内容" —— 告警行带上前台进程名本来就会超过 400 字节。 */
        {
            char longMsg[600];
            memset(longMsg, 'x', sizeof(longMsg) - 1);
            longMsg[sizeof(longMsg) - 1] = 0;
            RecHistAdd("AN 长行 %s", longMsg);
            RecToggle(REC_SRC_TRAY);
            WCHAR log3[MAX_PATH];
            wcscpy_s(log3, MAX_PATH, g_logPath);
            CHECK(LogHasIn(log3, "AN 长行 xxxx"),
                  "AN: 超长前情行被截断但仍保留内容（不会被清空）");
            RecToggle(REC_SRC_TRAY);
            CHECK(!g_recording.load(), "AN: 收尾 —— 记录已关闭");
        }
    }

    /* ---- 场景AO：主线程停顿只进"前情" ----
       停顿期间系统会跳过钩子事件（最容易漏掉的是抬起 —— 卡键的上游），所以要
       留证据；但它**不再**当场写盘、也不再弹气泡。 */
    {
        if (g_state.paused) ApplyPauseState();
        if (g_recording.load()) RecToggle(REC_SRC_CHORD);
        RecToggle(REC_SRC_TRAY);                 /* 先开一份，把缓冲清进去 */
        RecToggle(REC_SRC_TRAY);
        WCHAR balBefore[260];
        wcscpy_s(balBefore, 260, g_balloonPath);
        s_lastTick = GetTickCount64() - 2000;    /* 伪造：上一拍在 2 秒前 = 停顿约 1 秒 */
        WatchTick();
        CHECK(_wcsicmp(balBefore, g_balloonPath) == 0, "AO: 停顿不弹任何气泡");
        RecToggle(REC_SRC_TRAY);                 /* 这一次的前情里应当带上那行停顿 */
        WCHAR logStall[MAX_PATH];
        wcscpy_s(logStall, MAX_PATH, g_logPath);
        CHECK(LogHasIn(logStall, "主线程停顿"), "AO: 停顿被记进前情，开记录时一并带出");
        RecToggle(REC_SRC_TRAY);
        CHECK(!g_recording.load(), "AO: 收尾 —— 记录已关闭");
    }

    /* ---- 场景AP：日志文件名与行首日期 ----
       一次记录一个文件（`CapsEnhance-<YYYYMMDD>-<HHMMSS>.log`，同一秒再开带
       序号）；行首是完整日期。**不开记录就不写任何日志**，所以这里顺带钉住
       "结束之后那几行收尾仍落回同一份文件"（事后最常回看的就是它们）。 */
    {
        SYSTEMTIME st; memset(&st, 0, sizeof(st));
        st.wYear = 2026; st.wMonth = 3; st.wDay = 7;
        st.wHour = 8;    st.wMinute = 9; st.wSecond = 10;

        WCHAR sess[MAX_PATH];
        log_sess_name(sess, MAX_PATH, L"D:\\x\\log", &st, 0);
        CHECK(wcscmp(sess, L"D:\\x\\log\\CapsEnhance-20260307-080910.log") == 0,
              "AP: 会话日志名是 <日期>-<时分秒>");
        log_sess_name(sess, MAX_PATH, L"D:\\x\\log", &st, 3);
        CHECK(wcscmp(sess, L"D:\\x\\log\\CapsEnhance-20260307-080910-3.log") == 0,
              "AP: 同一秒里再开记录带序号，不盖掉上一份");

        /* 行首日期：真写一行、再读回来判形状 */
        if (g_state.paused) ApplyPauseState();
        if (g_recording.load()) RecToggle(REC_SRC_CHORD);
        RecToggle(REC_SRC_TRAY);
        CapLog("AP 行首日期标记");
        WCHAR logA[MAX_PATH];
        wcscpy_s(logA, MAX_PATH, g_logPath);
        char head[64];
        BOOL hasLine = LogLineWith(logA, "AP 行首日期标记", head, sizeof(head));
        CHECK(hasLine && IsDatePrefix(head), "AP: 日志行首是完整日期 <YYYY-MM-DD> <时:分:秒.毫秒>");
        RecToggle(REC_SRC_TRAY);                 /* 结束记录 */
        CapLog("AP 结束后的收尾行");
        CHECK(LogHasIn(logA, "AP 结束后的收尾行"),
              "AP: 结束记录之后的收尾行仍落在同一份文件里（点开就能看到）");
        CHECK(!g_recording.load(), "AP: 收尾 —— 记录已关闭");
    }

    TfSummary(fails);
    TstSandboxClose();   /* 正常结束也走同一套收尾：还原光标与原来的前台窗口 */
    return fails;
}
