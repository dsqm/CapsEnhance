#include "cap.h"

/* 全局钩子句柄 */
HHOOK g_hook = NULL;
GlobalState g_state;

/* 「最近一次看到输入」的时刻（GetTickCount64），**键盘与鼠标分开记**。
   用途：记录模式的开场快照写一行"钩子到底有没有在收" —— 键盘事件数一直是 0
   就说明按键根本没进来（钩子没装上 / 被摘除 / 被 UIPI 滤掉），此时"Caps 没
   反应"与"映射失效"是同一件事。

   为什么必须有"键盘 / 鼠标"两份：只记一份合并时间的话，鼠标一动就把时间刷新了，
   于是"键盘钩子瞎了"永远看不出来 —— 而那恰恰是最常见的失效（映射就是键盘）。
   两个钩子是两次独立的 SetWindowsHookEx，可以一个被摘、另一个还活着。

   读写都在主线程（钩子回调与定时器同在主线程），所以不需要 atomic。 */
static ULONGLONG s_lastKeyTick   = 0;
static ULONGLONG s_lastMouseTick = 0;
static LONGLONG  s_keyEvents     = 0;
static LONGLONG  s_mouseEvents   = 0;
/* 「物理按键」单算一份，**不含我们自己的注入**。
   为什么必须分开：`s_keyEvents` 要把注入算进去才能跟 GetLastInputInfo 同口径，
   但它涨了并不等于"用户按的键进来了" —— 我们自己注入的方向键也会让它涨。
   于是"虚拟机把键盘抓走、物理键一个都进不来"与"钩子好得很"在旧计数上长得一样。
   物理计数是 0（或长期不涨）才是"键根本没进来"的硬证据。 */
static LONGLONG  s_keyPhysEvents = 0;
static ULONGLONG s_lastPhysKeyTick = 0;
/* 最近一次**物理** Caps 按下的时刻。CapsLock 变了而这个不在 3 秒内 = 那一下不是
   用户按的 Caps（虚拟机 / 远程桌面进出会同步宿主机锁定键状态），不该算"映射失效"。 */
static ULONGLONG s_lastPhysCapsDown = 0;
ULONGLONG HookLastKeyTick(void)   { return s_lastKeyTick; }
ULONGLONG HookLastMouseTick(void) { return s_lastMouseTick; }
LONGLONG  HookKeyEventCount(void)   { return s_keyEvents; }
LONGLONG  HookMouseEventCount(void) { return s_mouseEvents; }
LONGLONG  HookKeyPhysCount(void)    { return s_keyPhysEvents; }
ULONGLONG HookLastPhysKeyTick(void) { return s_lastPhysKeyTick; }
ULONGLONG HookLastPhysCapsDown(void) { return s_lastPhysCapsDown; }

/* 宽字符串 -> UTF-8，只给日志用。
   **日志里不能用 `%S` / `%ls` 打宽字符串**：那走的是 CRT 的窄字符转换（默认
   "C" locale 只认 ASCII），进程名里带中文或全角括号时，`_s` 变体会把整行清空
   （于是日志里只剩一个 `!! `），`vfprintf` 变体会截在半路。实测吃过这个亏。 */
static void HookW2U8(const WCHAR* s, char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!s || !s[0]) return;
    WideCharToMultiByte(CP_UTF8, 0, s, -1, out, (int)cap, NULL, NULL);
}

/* C（CapsLock）实时状态：键盘钩子回调写，鼠标钩子回调与窗口消息处理读
   —— 三者都在主线程上串行（见 cap.h 的 volatile 分界说明）。
   修饰模式（增强/选区）的按住位图不在这里 —— 它在 keymap.c 的模式表里，
   由 ModeKeyEvent 维护、ModeDown 查询（唯一判据，见 cap.h）。
   钩子从不判断"按的是 D 还是 Alt"，只问"这个键属于哪个模式"。 */
volatile BOOL g_cMod = FALSE;

/* 真实 Shift 的按住状态：键盘钩子回调写，鼠标钩子回调读（同在主线程）。
   用途只有一个 —— **Caps + Shift + 滚轮 = 横向滚动**。
   注意与 keymap.c 的"选区模式"（默认 F，作用是给动作加 Shift）不是一回事：
   那是"模拟 Shift 的效果"，这里读的是**用户真的按着 Shift**。
   为什么不在鼠标钩子里直接调 GetAsyncKeyState：那个回调在全局鼠标输入的关键
   路径上（每次鼠标移动都进来），任何系统查询都会明显加剧鼠标卡顿 —— 所以状态
   由键盘钩子维护、鼠标钩子只读几个 volatile 变量（与 g_cMod 同一套做法）。 */
volatile BOOL g_shiftMod = FALSE;
static volatile DWORD s_shiftMask = 0;   /* bit0=左 Shift, bit1=右 Shift */

/* 注：g_actEnh / g_actShf / g_btnCount 是和弦引擎状态，定义在 main.c。
   实际发送跑在 act.c 的工作线程上，快照随 ActJob 传递，这里不再持有。 */

/* 物理按键状态表：只记录真实（非注入）按键的按下/抬起。
   GetAsyncKeyState 反映的是 OS 的"逻辑"状态——被注入的键同样会置位，
   因此它区分不了"用户真的按着"和"键卡住了"。必须由钩子自己维护物理状态，
   这正是 AHK 安装键盘钩子后能分辨 GetKeyState(,"P") 物理状态的原因。

   三态取值：
     0 = 确认抬起（钩子见过抬起，或从未见过按下）
     1 = 按下，且**钩子亲眼见过**这个按下 —— 最可信的"用户正按着"
     2 = 按下，但来自**启动播种**（PhysSeedFromLogical：钩子装上之前就已
         按下，钩子没见过按下事件）—— "用户正按着"与"早已卡住"在字节层面
         同态，种子分不清。消费方按需取舍：钩子逻辑（吞放判定等）两种按下
         一视同仁（PhysKeyDown）；清卡键在**重启/退出**时只认 1（见 send.c，
         这正是"重启能清掉别的程序留下的卡键"的实现点）。
   钩子见到的真实 down 会把 2 升级成 1（用户又按了一次，转正）。 */
static volatile BYTE g_phys[256];
/* 该键这一次按下是哪一刻（GetTickCount64；0 = 没按着）。
   只给日志用：挡住 Caps 的那个键按了多久，是"人手按着"与"幽灵卡键"最直观的
   区别 —— 日志里出现"按于 900 秒前"就基本可以断定是后者。 */
static ULONGLONG s_physTick[256];
BOOL PhysKeyDown(int vk) {
    if (vk < 0 || vk > 255) return FALSE;
    return g_phys[vk] != 0;
}
BOOL PhysKeyObservedDown(int vk) {
    if (vk < 0 || vk > 255) return FALSE;
    return g_phys[vk] == 1;
}

/* 装好钩子后调用：把"此刻逻辑按下"的键标记为**播种按下**（三态里的 2）。
   钩子还没见过这些键的按下事件，不能冒充"亲眼所见"；它们是否真的是
   用户在按，由消费方决定怎么用（见 g_phys 的三态说明）。 */
void PhysSeedFromLogical(void) {
    static const int vks[] = {
        VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL,
        VK_LMENU,  VK_RMENU,  VK_LWIN,     VK_RWIN, VK_CAPITAL
    };
    for (int i = 0; i < (int)(sizeof(vks) / sizeof(vks[0])); i++)
        if (GetAsyncKeyState(vks[i]) & 0x8000) g_phys[vks[i]] = 2;
    /* Shift 位图同步种子化：否则"启动前就按着 Shift"时 Caps+滚轮不会横向滚动 */
    s_shiftMask = 0;
    if (g_phys[VK_LSHIFT]) s_shiftMask |= 1u;
    if (g_phys[VK_RSHIFT]) s_shiftMask |= 2u;
    g_shiftMod = (s_shiftMask != 0);
}

/* 同时按住的触发键集合（每个动作一个 bit）。
   原来只用一个 g_downAct：J 按住时再按 K 会把 J 顶掉，于是 J 的抬起
   再也发不出去（g_downAct 已不是 J），引擎收不到 UP 就永远重复 J —— 
   "按住 Caps 同时按 J 和 K 会一直输出左键"就是这么来的。 */
static volatile DWORD g_downMask = 0;

/* `（探测键）的按下沿闩锁：**必须是文件作用域** ——
   它原来写成一个 `static volatile BOOL armed` 的函数内静态变量，于是复位路径
   （ModHoldReset）够不到它，而"松 C 之前先松 `" 的场景下，那个 keyup 会走
   `if (!g_cMod) 放行` 分支直接出去，闩锁永远保持 TRUE：下一次 C+` 的首次按下
   不触发探测（"有时要按两下"）。复位时必须能清它，所以提到文件作用域。 */
static volatile BOOL g_probeArmed = FALSE;

/* ---------- 单键切换输入法（判定在这里，干活在 src/ime.c 的专用线程） ----------
   "单击"的判据两边不同，因为两个键的身份不同：
     · Caps 是**和弦首键**：按下即吞、期间任何动作都由我们产生。所以"松手时
       本次会话没触发过任何动作"就等价于单击 —— 按多久都算，不需要时间上限。
     · Shift 是**真实的修饰键**，系统照常用它（Shift+A、Shift+点击…）。所以
       必须同时满足"期间没按过别的键"与"按得够短"才算单击（IME_TAP_MS）。
   判定都只动几个内存变量，真正的查询（黑名单 / 键盘布局 / 跨进程发消息）全在
   ime.c 的工作线程上 —— 钩子路径上不为此增加任何系统调用。 */
static BOOL      s_capsUsed = FALSE;    /* 本次 Caps 会话是否产生过动作 */
static BOOL      s_shiftArmed = FALSE;  /* 某个 Shift 已按下、期间没别的键 */
static int       s_shiftVk = 0;         /* 上面那个"某个 Shift"是哪个 */
static ULONGLONG s_shiftTick = 0;       /* 它按下的时刻（判"按得够短"） */

/* ---------- Hyper 透传：哪些键已经由我们重放过 ----------
   懒按下（见 send.c）之后，未映射键的物理 down 被吞、由我们发一条合成的
   [三键↓ 键↓]。这张表就是"这个键的 down 是我们发的"，用途有两个：
     · 自动重复（同一个键的重复 down）要转发一条 down，而不是重新 arm；
     · 抬起时才知道该发 [键↑ 三键↑]（没发过的 up 什么都不用做）。
   值域就是 VK（0..255）。只在钩子线程访问，无需加锁。 */
static BOOL s_hyperSent[256];

/* 和弦结束 / 暂停 / 重启时收尾：把仍按着的 Hyper 键逐个补抬起（否则目标
   永远认为它们按着），再让 send.c 抬三键。 */
static void HyperReleaseAll(void) {
    for (int vk = 0; vk < 256; vk++) {
        if (!s_hyperSent[vk]) continue;
        s_hyperSent[vk] = FALSE;
        SendHyperKeyUp(vk);
    }
    SendHyperReset();
}

/* 本次 Caps 是否"决定不介入"（反着按：见 ChordKeyHeldBeforeCaps）。
   down 时决定一次，up 沿用 —— 与 g_cMod 一样是"一次会话一份决定"。 */
static volatile BOOL g_capsSkip = FALSE;

/* ---------- "这一次按下被我们吞掉"的记账（卡键的根因） ----------
   一个键的 keydown 与 keyup 必须**同进同出**：要么都放行、要么都吞掉。
   一吞一放会让系统侧状态错位，而危险方向是"down 放行、up 被吞" ——
   系统此后一直认为该键按着，用户看到的就是"卡键"。

   实测：**先按 Alt，再按 Caps，然后先松开 Alt** ——
     · Alt down 时 Caps 还没按（g_cMod 为假）→ 走放行分支，系统看到了 Alt 按下；
     · 之后 Caps 按住期间松开 Alt → 那次 keyup 被"C 按住期间修饰键不外泄"
       吞掉，而往后没有任何人补发 Alt 的抬起 → 目标程序里 Alt 永久按下。
   反过来的顺序（down 吞、up 放行）不会卡键，但会把一个孤立的 keyup 漏给
   目标程序 —— "C 按住期间的键不外泄"这个承诺就破了。

   规则：**up 沿用这一次 down 的决定**。记账按 VK 一位、每次物理按下先清零，
   down 被吞才置位，抬起只在这一位置位时吞。

   ★ 为什么必须是"这一次按下"而不是一张跨按下的表：漏收一次抬起（主线程停顿
   期间系统跳过钩子、锁屏、虚拟机抓走键盘）会让跨按下的记录**永久留着**。之后
   用户真的按一下那个键（down 放行），它的 up 却撞上那条残留记录被吞掉 ——
   系统侧从此认为该键一直按着。再往后每次按 Caps 都被
   ChordKeyHeldBeforeCaps 判成"已有映射相关键按住"而整段放行，映射就此失效，
   而且没有任何钩子路径能清（重启或外部清卡键工具才修得回来）。
   单字节标记下，那条残留会被下一次按下自动冲掉。

   只在钩子线程访问，无需加锁。 */
static BYTE s_swallowed[256];

static BOOL IsModifierVk(int vk) {
    switch (vk) {
    case VK_LSHIFT: case VK_RSHIFT:
    case VK_LCONTROL: case VK_RCONTROL:
    case VK_LMENU: case VK_RMENU:
    case VK_LWIN: case VK_RWIN:
        return TRUE;
    default:
        return FALSE;
    }
}
/* down 被吞 -> 置位，等它的 up 来配对 */
static void SwallowNote(int vk) {
    if (vk >= 0 && vk < 256) s_swallowed[vk] = 1;
}
/* up 来了 -> 只有**这一次按下**的 down 被我们吞过才吞；否则交回系统。
   交回系统是这套记账的要点：down 放行过、up 却吞掉，就是上面说的卡键。 */
static BOOL SwallowTake(int vk) {
    if (vk < 0 || vk > 255 || !s_swallowed[vk]) return FALSE;
    s_swallowed[vk] = 0;
    return TRUE;
}

/* "放行"的统一出口：若这个键的 down 曾被我们吞掉，那这次 up 也必须吞。
   **必须只在放行点使用** —— 记账绝不能挡在内部处理之前，否则"吞掉 up"
   会连带把 WM_TRIG_UP 之类的内部投递一起吃掉（实测：引擎再也收不到抬起，
   短点不开火、长按停不下来）。内部处理与"是否放行给系统"是两件事。 */
#define PASS_OR_SWALLOW(vk, down) \
    (((!(down)) && SwallowTake(vk)) ? 1 : CallNextHookEx(g_hook, nCode, wParam, lParam))

/* 早退分支里"吞 up / 放 up"的统一出口（内部处理已经做完，只剩这一个决定）：
   同样只认这一次按下的记账，没有登记的 up 一律交回系统。 */
#define SWALLOW_UP_OR_PASS(vk) \
    (SwallowTake(vk) ? 1 : CallNextHookEx(g_hook, nCode, wParam, lParam))

/* ---------- 自动屏蔽：[AutoDisable] 名单里的程序在前台时整段不介入 ----------
   "不介入"的含义与"暂停映射"一样彻底：CapsLock 恢复正常功能、C+任意键照常
   打字、Caps+滚轮也不放大 —— 走的正是"反着按"那条已经在用的路径
   （g_capsSkip），所以吞/放天然对称，不会出现"down 放行、up 被吞"的卡键。

   为什么不做成"运行时开关 g_state.paused"：那份状态是**用户显式**切换的，
   自动屏蔽是**按前台程序**随时可能变的。两套原因混进同一个标志，就分不清
   "用户自己暂停的"和"程序自动让开的"（托盘该显示哪个？恢复时该听谁的？）。
   于是这里只在"按下 Caps 的那一刻"判定一次，本次和弦整个走不介入路径。

   判定时机是**按下 Caps 那一刻**而不是每次按键：命中查询要查前台窗口的进程
   名（OpenProcess + QueryFullProcessImageName），而名单为空时它一次系统调用
   都不做（config.c 的 MatchFocus 先短路）—— 所以"没人用这个功能"时零成本。 */
static BOOL s_autoDisabled = FALSE;   /* 上次判定结果：只在**变化**时通知主线程改提示 */

/* 变化时才 PostMessage：提示更新要走一次 Shell_NotifyIcon，
   没必要为每一次 Caps 按下都做（按住不放重复按 Caps 是很常见的）。 */
static void AutoDisableNotify(BOOL hit) {
    if (hit == s_autoDisabled) return;
    s_autoDisabled = hit;
    PostMessageW(g_mainWnd, WM_AUTODISABLE, (WPARAM)(hit ? 1 : 0), 0);
}
static BOOL AutoDisableHit(void) {
    return ConfigIsAutoDisabled(GetForegroundWindow());
}

/* ---------- Caps 必须是本次和弦的**第一个**键 ----------
   反着按的组合（先按 Alt 之类、再按 Caps）本程序**完全不处理**，
   只拦截"Caps 开头"的和弦。

   这不只是偏好，也是上面那个卡键的必要防线：Caps 之前若已有键被系统看到
   （down 已放行），我们随后开始吞它的 up 就必然不对称。与其逐键补救，
   不如**整条会话都不介入** —— Caps 与相关键全按系统原生行为走，天然对称。

   判据用 g_phys（钩子自己维护的**物理**按下表，不含注入），覆盖三类键：
     · 修饰键（Alt/Ctrl/Shift/Win 左右）—— 系统的组合键语义会被我们打断；
     · 触发键（J K L I P ; R W Space Tab N O）与模式激活键（默认 Alt/F）；
     · 诊断键 `。
   键位表是数据的，所以这里一律查询（ActOfVk / ModeFindByVk），不写死键名；
   以后改键位不用回来改这里。

   与"系统是否也认为它按着"交叉校验（SysKeyHeld），两个作用：
     ① 只对有物理按下的键查（通常 0~2 次；Caps 按下又是极低频事件），
        不构成钩子路径上的负担；
     ② **修正残留**：物理表说按着、系统并不认为按着 —— 说明我们漏收过某个
        抬起事件（例如锁屏时松开了键）。这种残留若不管，往后每一次 Caps
        都会被跳过（表现为 Caps 突然完全失效、CapsLock 也不切换），所以顺手
        清掉物理位。

   ★ 只认 g_phys==1（钩子**亲见**的按下）。==2 是启动/暂停复位时按"系统此时
   认为按着"播种进来的（PhysSeedFromLogical）：它分不清"用户正按着"与"系统侧
   早有一个卡住的键"，而后者一旦被当成"反着按"就会**永久**挡住 Caps —— 播种态
   出现的时机（锁屏解锁、暂停恢复）恰恰是外部卡键最多的时候。吞放配对已经不
   依赖它维持对称（见 s_swallowed 的说明），所以这里让它不参与判定。

   SysKeyHeld 走一层可替换的函数指针：单元测试是**直接调用**这个钩子过程的，
   系统并不知道那些伪造事件，所以测试会把它替换成自己的状态表，从而能真实
   地验证"反着按不介入"与"吞放必须成对"这两条。 */
static BOOL (*g_sysKeyHeld)(int vk) = NULL;
static BOOL SysKeyHeld(int vk) {
    if (g_sysKeyHeld) return g_sysKeyHeld(vk);
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

static BOOL ChordKeyHeldBeforeCaps(int* whoVk) {
    if (whoVk) *whoVk = -1;
    for (int vk = 1; vk < 256; vk++) {
        if (vk == CLI_CAPS || !g_phys[vk]) continue;
        if (!SysKeyHeld(vk)) { g_phys[vk] = 0; continue; }
        if (g_phys[vk] != 1) continue;        /* 播种态：没亲见过按下，不算 */
        if (IsModifierVk(vk) || ActOfVk(vk) != ACT_NONE ||
            ModeFindByVk(vk) >= 0 || vk == PROBE_KEY) {
            if (whoVk) *whoVk = vk;
            return TRUE;
        }
    }
    return FALSE;
}

/* Caps+左键拖动：**down 被吞过，up 就必须吞** —— 与键盘那套 s_swallowed 是
   同一条"吞放配对"规矩（只吞 down 会让目标程序认为按键一直按着）。
   Caps 中途松开（拖拽提前结束）时这个标志**不清**：那次 up 仍要吞 —— 只吞
   down 不吞 up 会把"一直按着"的左键留给目标程序（与键盘那套 SwallowNote
   同一条规矩）。配对出表在 LowLevelMouseProc 的两处 WM_LBUTTONUP。
   定义在 ModHoldReset 之上：暂停/重启那条路必须能清它。 */
static volatile BOOL g_dragSwallowUp = FALSE;

/* 清"按住状态"。暂停/重启时会漏掉抬起事件（钩子被跳过），留着就会粘住 ——
   比如暂停期间松开 Shift，恢复后 g_shiftMod 还是 TRUE，Caps+滚轮会莫名变成
   横向滚动；` 的按下沿闩锁、吞放记账同理。所以复位时主动清掉。 */
void ModHoldReset(void) {
    g_cMod = FALSE;
    s_shiftMask = 0;
    g_shiftMod = FALSE;
    g_downMask = 0;
    g_probeArmed = FALSE;
    g_capsSkip = FALSE;
    memset(s_swallowed, 0, sizeof(s_swallowed));
    s_capsUsed = FALSE;
    s_shiftArmed = FALSE;
    ModeResetAll();
    /* 拖拽也在这里收手：暂停/重启会跳过钩子回调，"松开 Caps 结束拖拽"那条
       路径（键盘钩子里的 DragEnd）可能根本收不到事件，留着就是恢复之后窗口
       还在跟手、而左键的抬起被吞掉。DragEnd 不依赖拖拽是否在进行。 */
    DragEnd();
    g_dragSwallowUp = FALSE;
    /* Hyper 透传也在这里收手：暂停/重启会跳过钩子回调，"松开 C 再松开 G"
       那条路径根本收不到（同上面 DragEnd 的理由），合成的 G↓ 与三键不能
       留到恢复之后。幂等：本来就没按着时这是一次空操作。 */
    HyperReleaseAll();
    /* ★ g_phys 必须**重新播种**，不是"留着不动"：暂停期间钩子在记录它之前就
       早退了（见本文件 paused 分支），所以"暂停时按住、恢复以后才松"的
       Alt/Ctrl/Shift 从没进过这张表。恢复后按下 Caps 时 ChordKeyHeldBeforeCaps
       查表认定"没有键先按过"→ 开始介入 → 那一下抬起被无条件吞掉，目标程序
       从此认为该修饰键一直按着 —— 正是 s_swallowed 那套配对规矩要防的事故。
       播种态（2）只用来维持这条对称性，不参与"反着按"判定（见该函数）。 */
    PhysSeedFromLogical();
}

/* 发一次动作。目标键与属性都来自键位表（src/keymap.c）：
   · 目标虚拟键用 ActOutVk —— 表里 outVk=0 的动作（按词跳转/诊断）不走这里；
   · 带 ACTF_NO_SHIFT 的动作（开关键）即便选区模式生效也裸发。
   shift 是**开火快照**里的选区模式，不是"此刻按着 F 吗"。 */
void SendActOnce(int act, BOOL shift) {
    int vk = ActOutVk(act);
    if (!vk) return;
    SendKeyOnce(vk, ActHasFlag(act, ACTF_NO_SHIFT) ? FALSE : shift);
}

/* 松手补齐：仅增强模式（快照 enh 为真）时补到 3 次；已发送次数由调用方
   （引擎）给出，本函数不回写任何全局状态。
   排除规则也来自键位表的标志，不再一个一个列举动作 id：
     · ACTF_WORDJUMP    —— 按词跳转不走按键发送，补齐无意义；
     · ACTF_SINGLE_SHOT —— 翻转动作补齐会把"切一次"变成"切三次"（净效果又回到
       原状态），这正是 caps+tab 时灵时不灵的成因之一。 */
void ReleaseFill(int act, BOOL enh, BOOL shift, int count) {
    if (!enh) return;
    if (count >= 3) return;
    if (ActHasFlag(act, ACTF_WORDJUMP))    return;
    if (ActHasFlag(act, ACTF_SINGLE_SHOT)) return;
    while (count < 3) { SendActOnce(act, shift); count++; }
}

/* ---------- 触发键按下/抬起时随消息带走"这一刻"的修饰快照 ----------
   **按下**那条（WM_TRIG_DOWN）的 lParam 是**权威的开火快照**：main.c 处理
   这条消息时把 TRIGF_* 取进 g_actEnh / g_actShf，再加进日志（见 SnapMods）。
   **抬起**那条（WM_TRIG_UP）的 lParam 目前只投递、没有读者；留着以备日志
   需要"抬起时修饰还在不在"。
   两条都必须取**事件发生那一刻**的值：钩子回调与主线程的消息处理是异步的，
   "点按 J"之后立刻松开 Alt 时，Alt 的抬起已经在钩子里清掉了按住位图，
   主线程现读会读到"Alt 已松"，该带增强的那一发就变成裸动作。 */
static LPARAM ModeSnapFlags(void) {
    LPARAM f = 0;
    if (ModeDown(MODE_ENHANCE)) f |= TRIGF_ENH;
    if (ModeDown(MODE_SHIFT))   f |= TRIGF_SHF;
    return f;
}

/* 是否软件注入的按键（避免自己被自己触发） */
static BOOL IsInjected(const KBDLLHOOKSTRUCT *p) {
    return (p->flags & LLKHF_INJECTED) != 0;
}

/* 底层键盘钩子过程 */
LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION) {
        s_lastKeyTick = GetTickCount64();      /* 开场快照/诊断用，必须在任何早退之前 */
        s_keyEvents++;
        KBDLLHOOKSTRUCT *p = (KBDLLHOOKSTRUCT*)lParam;
        BOOL down = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
        int  vk   = (int)p->vkCode;
        /* 虚拟键码是单字节，理论上必在 1..255；但下面所有表（g_phys /
           s_swallowed / s_hyperSent）都按 vk 索引，越界就是未定义行为。
           一行界外放行，换掉这一类隐患。 */
        if (vk < 0 || vk > 255) return CallNextHookEx(g_hook, nCode, wParam, lParam);
        if (!IsInjected(p)) {                  /* 物理按键单算一份，见 s_keyPhysEvents */
            s_keyPhysEvents++;
            s_lastPhysKeyTick = s_lastKeyTick;
            if (down && vk == CLI_CAPS) s_lastPhysCapsDown = s_lastKeyTick;
        }
        if (IsInjected(p)) return CallNextHookEx(g_hook, nCode, wParam, lParam);

        /* ---- "按任意键打断持续滚动"（2026-09-11 第二版） ----
           松手不再终止（滚起来就能松手读），所以终止条件改由"用户产生新输入"
           承担。位置很关键：放在 paused 判断与所有吞键分支**之前** —— 否则某些
           路径（暂停、反着按、C 会话内）永远走不到，就会出现"停不下来的滚动"。
           注入按键在上面已经被放行，所以我们自己的注入不会打断自己。

           ★ 只有**新按下**才算新输入：`g_phys` 在这里还是按下之前的快照（更新在
           下面），已经按着的键再来的 keydown 就是系统自动重复（typematic）。
           这一条是必需的，不是防抖 —— 按住 Caps/Alt 滚动时，被按住的键会持续
           重复，把重复也当成"新输入"，症状就是**滚一下就停**（第一格刚出去就被
           自己按住的那个键的重复打断）。这是"滚一下就停"的头号怀疑对象，但
           尚未在真机上逐事件坐实 —— 所以 act.c 的终止日志把 reason 与 vk 都写下来，
           下次出现可直接对上。（CapsLock 本身不重复：toggle 键；修饰键与普通键会。）
           没在滚动时它只是两次内存读，键盘热路径上可以接受。 */
        if (down && !PhysKeyDown(vk))
            ActAutoScrollInterrupt("按下按键", vk);

        if (g_state.paused) {
            /* 暂停期间完全不处理（连物理表都不更新）—— 但"暂停之前被我们
               吞过 down"的键，它的 up 仍要吞，否则又是"吞 down / 放 up"的
               不对称。这两条早退路径没有内部处理，记账放在这里最安全。 */
            if (!down && SwallowTake(vk)) return 1;
            /* 暂停中按 Caps 是"映射怎么突然没反应"最常见的成因之一，而这条
               路径原先一行日志都没有 —— 事后翻日志只能看到"什么都没有"。
               只在记录模式下写，且只认按下沿（Caps 不自动重复）。 */
            if (down && vk == CLI_CAPS) {
                if (g_recording.load())
                    CapLog("  Caps 不介入：暂停中");
            }
            return CallNextHookEx(g_hook, nCode, wParam, lParam);
        }

        /* 物理状态：注入的键在上面已放行，这里记录的都是真实按键。
           同时把"这一次按下"的吞/放记账清零：新的按下就是一个新的决定，
           上一次留下的位（哪怕它的抬起被漏收了）不许影响这一次。 */
        g_phys[vk] = (BYTE)(down ? 1 : 0);
        s_physTick[vk] = down ? s_lastKeyTick : 0;
        if (down) s_swallowed[vk] = 0;

        /* ---- 真实 Shift 跟踪（无条件，未按 C 时也要跟） ----
           只在按下/抬起时更新一个位图；左右各一位，免得"两个 Shift 只松一个"
           被误判成全部抬起。放在最前面是因为鼠标钩子要用它判断横向滚动，
           而那时可能已经过了 `if (!g_cMod)` 的放行分支。 */
        if (vk == VK_LSHIFT || vk == VK_RSHIFT) {
            DWORD bit = (vk == VK_LSHIFT) ? 1u : 2u;
            if (down) s_shiftMask |= bit; else s_shiftMask &= ~bit;
            g_shiftMod = (s_shiftMask != 0);
            /* ---- 单击 Shift = 切输入法 ----
               按下记下"待判定"，抬起时若①还是同一个 Shift ②期间没按过别的键
               ③按得够短，就算一次单击 -> 投递给 ime.c。
               两个 Shift 同时按（s_shiftArmed 已为真）-> 取消判定：那是组合键
               的一部分，不是"点一下 Shift"（同时也免掉"松一个留一个"的歧义）。 */
            if (down) {
                if (s_shiftArmed) s_shiftArmed = FALSE;
                else {
                    s_shiftArmed = TRUE;
                    s_shiftVk = vk;
                    s_shiftTick = GetTickCount64();
                }
            } else if (s_shiftArmed && vk == s_shiftVk) {
                int k = (vk == VK_LSHIFT) ? IME_KEY_LSHIFT : IME_KEY_RSHIFT;
                s_shiftArmed = FALSE;
                if (!g_cMod && !g_state.paused &&
                    ConfigGetImeMode(k) != IME_MODE_OFF &&
                    GetTickCount64() - s_shiftTick <= (ULONGLONG)IME_TAP_MS)
                    ImeRequest(k);
            }
        }
        /* 期间按了别的键 -> 这一下 Shift 是修饰键，不是单击
           （Shift+A / Shift+方向 之类）。两个 Shift 之间不算（上面已处理）。 */
        if (down && s_shiftArmed && vk != VK_LSHIFT && vk != VK_RSHIFT)
            s_shiftArmed = FALSE;

        /* ---- C 键（CapsLock）自身 ----
           只有"Caps 是本次和弦第一个按下的键"时才介入；否则整条会话都不处理
           （反着按，见 ChordKeyHeldBeforeCaps）。介入与否在 down 时决定一次，
           up 沿用同一个决定（g_capsSkip）—— 两侧必须对称，否则不是漏了
           CapsLock 的切换，就是把它吞掉变成完全没反应。 */
        if (vk == CLI_CAPS) {
            if (down) {
                /* CapsLock 是 toggle 键，系统不对它发自动重复，所以每次
                   WM_KEYDOWN 都是"新按下"。顺手清掉上一次会话可能残留的
                   标记：万一上一次的 keyup 丢了（钩子被暂停/摘掉），这里
                   能自愈，而不会因为残留标记把 Caps 永久吞掉。
                   跳过分支不发任何消息 —— "不介入"就该完全不打扰，
                   连引擎状态都不碰（可能正有别的动作在跑）。 */
                g_cMod = FALSE;
                g_capsSkip = FALSE;
                /* 自动屏蔽：前台程序在名单里 -> 本次和弦完全不介入。
                   它排在"反着按"判定**之前**：让开的理由（程序要求）比"按法不对"
                   更根本，而且两者走同一条不介入路径，顺序不影响正确性。 */
                if (AutoDisableHit()) {
                    g_capsSkip = TRUE;
                    AutoDisableNotify(TRUE);
                    if (g_recording.load()) {
                        WCHAR pn[64] = L"?";
                        char pn8[192];
                        ConfigGetProcessName(GetForegroundWindow(), pn, 64);
                        HookW2U8(pn, pn8, sizeof(pn8));   /* 不能用 %S，见 HookW2U8 的说明 */
                        CapLog("  Caps 不介入：%s 在 [AutoDisable] 名单", pn8);
                    }
                    return CallNextHookEx(g_hook, nCode, wParam, lParam);
                }
                AutoDisableNotify(FALSE);
                int who = -1;
                if (ChordKeyHeldBeforeCaps(&who)) {
                    g_capsSkip = TRUE;      /* 本次会话完全不介入 */
                    if (g_recording.load()) {
                        /* ★ 这一行是"映射怎么突然没反应"的唯一现场：键名 + 按下
                           时长。时长是"人手按着"与"幽灵卡键"的分界 —— 几百秒前按下、
                           期间该键一个事件都没有的，只能是后者。 */
                        char kn[24]; VkNameA(who, kn, sizeof(kn));
                        ULONGLONG now = GetTickCount64();
                        ULONGLONG t = (who >= 0 && who < 256) ? s_physTick[who] : 0;
                        unsigned age = (t && now >= t) ? (unsigned)((now - t) / 1000) : 0;
                        CapLog("  Caps 不介入：%s(0x%02X) 按住中（按下 %u 秒前）",
                               kn, who, age);
                    }
                    return CallNextHookEx(g_hook, nCode, wParam, lParam);
                }
                g_cMod = TRUE;
                g_downMask = 0;
                s_capsUsed = FALSE;      /* 新一轮和弦：还没有任何动作发生 */
                g_probeArmed = FALSE;   /* 新一轮和弦：探测键从"未按过"开始 */
                /* "钩子确实收到了 Caps、并且我们接管了" —— 这是记录模式里判断
                   "按键到底有没有进来"的唯一硬证据。没有这一行时，日志里
                   "Caps+J 没反应"与"用户根本没按"看起来完全一样。
                   前台进程名一并记下：失效往往**只**发生在某个程序里
                   （提权窗口就是典型：UIPI 会把钩子投递整段滤掉）。 */
                if (g_recording.load()) {
                    WCHAR pn[64] = L"?";
                    char pn8[192];
                    ConfigGetProcessName(GetForegroundWindow(), pn, 64);
                    HookW2U8(pn, pn8, sizeof(pn8));   /* 不能用 %S，见 HookW2U8 的说明 */
                    CapLog("  Caps 按下：介入和弦（前台=%s）", pn8);
                }
                /* Hyper 透传（HyperPassthrough，默认关）**不在这里按三键** ——
                   它是懒按下：只有真的按下一个未映射键时才按（见下面的分支
                   与 send.c）。所以整个和弦期间滚轮/鼠标都不带修饰键。 */
                PostMessageW(g_mainWnd, WM_CAPS_DOWN, 0, 0);   /* 通知主线程复位 */
                return 1;
            }
            if (g_cMod) {
                g_cMod = FALSE;
                g_downMask = 0;
                if (g_recording.load())
                    CapLog("  Caps 抬起：%s", s_capsUsed ? "触发过动作" : "未触发动作（按单击）");
                /* 单击 Caps：本次会话没触发过任何动作 -> 强制切输入法。
                   放在最前面：DragEnd / 打断那些是收尾动作，不影响判定。
                   （"反着按"与"命中 [AutoDisable]"那两条路在 down 时就已放行，
                   g_cMod 为假，根本走不到这里 —— 与"整段不介入"天然一致。） */
                if (!s_capsUsed && ConfigGetImeMode(IME_KEY_CAPS) != IME_MODE_OFF)
                    ImeRequest(IME_KEY_CAPS);
                s_capsUsed = FALSE;
                /* 必须先清探测闩锁：若用户"按着 ` 直接松开 C"，` 的 keyup
                   会在上面 `if (!g_cMod) 放行` 分支出去，没人再清闩锁 ——
                   下一次 C+` 的首次按下就哑了。 */
                g_probeArmed = FALSE;
                /* Hyper 透传：松开 C 时把仍按着的 Hyper 键补抬起并抬三键。
                   懒按下之后三键是"跟着未映射键走"的，正常情况下这里本来就
                   没东西可按；但"按住 Hyper+G 的同时松开 C"会让 G 的 up 落到
                   和弦外（那条路只放行），合成的 G↓ 就永远没人配对了。 */
                HyperReleaseAll();
                DragEnd();                      /* C 松开：拖拽立即收手（若在拖） */
                SendArrowsRequestInterrupt();   /* C 松开：立即打断逐格输出 */
                PostMessageW(g_mainWnd, WM_CAPS_UP, 0, 0);
                return 1;
            }
            if (g_capsSkip) {           /* 反着按的那次会话：抬起来也放行 */
                g_capsSkip = FALSE;
                return CallNextHookEx(g_hook, nCode, wParam, lParam);
            }
            return 1;
        }

        /* ---- 修饰模式的激活键（默认 增强=Alt、选区=F） ----
           哪些键属于哪个模式由 keymap.c 的模式表决定（可由配置改），这里只问
           "这个 vk 属于哪个模式" —— 所以"以后换掉增强键"不用动这里一行。

           **始终跟踪**按下/抬起（没按 C 时也跟踪）：否则"没按 C 的时候松开
           修饰键"会让按住位图残留，之后按 C 再随便一滚就被当成增强模式。
           仅在 C 按住期间屏蔽这些键；不按 C 时完全放行（Alt / F 都按系统
           原生行为）。
           Alt 单独按下时系统发 WM_SYSKEYDOWN（上面的 down 判断已覆盖），
           屏蔽掉它就不会出现"Alt 被系统看到后激活菜单栏"的情况。 */
        int mode = ModeFindByVk(vk);
        if (mode >= 0) {
            BOOL was = ModeDown(mode);
            ModeKeyEvent(mode, vk, down);
            if (was && !ModeDown(mode))          /* 最后一个激活键也抬起了 */
                PostMessageW(g_mainWnd, WM_MODE_UP, (WPARAM)mode, 0);
            /* 记录模式下把模式键自己的按下/抬起也打出来：排查"没按 F 却带选区"
               （= 按住位图残留）时，这是唯一能证明"F 到底按没按"的证据 —— 否则
               只能从触发键的 enh/shf 字段反推，而那一层看到的正是被怀疑的东西。 */
            if (g_cMod && g_recording.load())
                CapLog("  [模式] %s vk=0x%02X %s -> 生效=%d",
                       (mode == MODE_ENHANCE) ? "增强(Alt)" : "选区(F)",
                       vk, down ? "按下" : "抬起", (int)ModeDown(mode));
            if (!g_cMod) return PASS_OR_SWALLOW(vk, down);
            /* C 按住期间：修饰键本身不外泄。抬起照"这一次按下"的决定走 ——
               down 当时放行过（比如先按 Alt 再按 Caps 时那一下），up 也必须
               放行，否则系统侧会永久认为它按着（卡键）。 */
            if (down) { SwallowNote(vk); return 1; }
            return SWALLOW_UP_OR_PASS(vk);
        }

        /* ---- 未进入映射模式：放行 ---- */
        if (!g_cMod) return PASS_OR_SWALLOW(vk, down);

        /* ---- C 按住期间：` 键触发焦点探测（仅按下沿） ---- */
        if (vk == PROBE_KEY) {
            if (down) SwallowNote(vk);
            if (down && !g_probeArmed) {
                if (g_cMod) s_capsUsed = TRUE;  /* 和弦确实触发了动作 */
                g_probeArmed = TRUE;
                PostMessageW(g_mainWnd, WM_PROBE, 0, 0);
            } else if (!down) {
                g_probeArmed = FALSE;
            }
            if (down) return 1;
            return SWALLOW_UP_OR_PASS(vk);
        }

        /* ---- 触发键 ---- */
        int act = ActOfVk(vk);
        if (act != ACT_NONE) {
            DWORD bit = (DWORD)1 << act;
            if (down) {
                SwallowNote(vk);
                if (g_cMod) s_capsUsed = TRUE;   /* 和弦确实触发了动作 */
                if (!(g_downMask & bit)) {       /* 去抖：忽略系统自动重复 */
                    g_downMask |= bit;
                    /* 正在逐格输出且按下了不同触发键（改道）：立即打断 */
                    if (SendArrowsConflicts(act))
                        SendArrowsRequestInterrupt();
                    /* 修饰快照随消息带走（= **按下那一刻**的状态）。引擎在
                       处理这条消息时就开火，不能再现读 ModeDown：钩子回调与
                       主线程是异步的，"点按 J 后立刻松 Alt"时按住位图早已在
                       钩子里被清掉，现读会读到"Alt 已松"，点按补齐于是
                       时有时无。 */
                    PostMessageW(g_mainWnd, WM_TRIG_DOWN, (WPARAM)act,
                                 ModeSnapFlags());
                }
            } else {
                BOOL sw = SwallowTake(vk);       /* 这次 up 是否吞，看此次按下的记账 */
                if (g_downMask & bit) {          /* 每个键都能拿到自己的抬起 */
                    g_downMask &= ~bit;
                    PostMessageW(g_mainWnd, WM_TRIG_UP, (WPARAM)act,
                                 ModeSnapFlags());   /* 事件时刻的修饰快照 */
                }
                if (!sw) return CallNextHookEx(g_hook, nCode, wParam, lParam);
            }
            return 1;
        }

        /* C 按住期间其它普通键。
           Hyper 透传（HyperPassthrough，默认关）是**懒按下**：三键平时不按，
           按下未映射键的这一刻才按（顺序：三键↓ -> 键↓，见 send.c 的
           SendHyperKeyDown），最后一个这类键抬起就抬。所以：
             · 物理键一律**吞掉** —— 不能放行。放行的物理键会抢在三键之前
               到达目标（它就卡在这个回调里），目标/AHK 看到的是一个不带修饰键
               的普通键（Hyper+G 变成 g）。必须由我们按序重放。
             · 自动重复（down 已记过）转发一条 down 即可，三键已经按着。
           arm 不起来（有发键突发在跑、三键摘着）时**不发裸键**：把这一对
           down/up 都吞掉，宁可丢一次按键，也不往目标里塞杂字符。
           修饰键例外：始终吞（配对记账）—— 它们只会徒增"Alt 菜单/开始菜单/
           组合键失控"一类副作用，外部工具要的只是普通键 + 三键态。 */
        if (IsModifierVk(vk)) {
            if (down) { SwallowNote(vk); return 1; }
            return SWALLOW_UP_OR_PASS(vk);
        }
        if (CfgBool(CFG_HYPER_PASSTHROUGH)) {
            if (down) {
                if (s_hyperSent[vk]) {
                    SendHyperKeyRepeat(vk);
                } else if (SendHyperKeyDown(vk)) {
                    s_hyperSent[vk] = TRUE;
                    s_capsUsed = TRUE;   /* 透传也算"和弦做过事"：之后松手不切输入法 */
                }
            } else if (s_hyperSent[vk]) {
                s_hyperSent[vk] = FALSE;
                SendHyperKeyUp(vk);
            }
            return 1;
        }
        /* 关闭：维持既有承诺 —— C 按住期间全部屏蔽。
           按下不再"只记修饰键"：普通键也一并记账，于是它的抬起同样只在本轮
           按下被吞时才吞 —— 一一配对，任何一路都不会给系统留下"按着不放"。 */
        if (down) { SwallowNote(vk); return 1; }
        return SWALLOW_UP_OR_PASS(vk);
    }
    return CallNextHookEx(g_hook, nCode, wParam, lParam);
}

/* ================= 鼠标钩子：按住 C 时的滚轮 =================
   三种语义，按 Shift > 增强修饰 > 无修饰 的优先级判定：

     · Caps+Shift（真实 Shift）：**横向滚动** —— 换轴向，物理格**吞掉**
       （放行就是"横一下、纵一下"的混滚，见下面 SendWheelHNotches 的说明）；
     · Caps + 增强修饰（默认 Alt）：**持续滚动** —— 滚一下就自己一直滚；
       物理格也**吞掉**：这时滚轮是"控制杆"而不是滚动器 —— 同向滚一下的
       唯一语义是**提速**，不该再顺带真滚一格（那就成了"提速 + 多滚一格"的
       双重效果）。启动时吞掉也不会没反馈：工作线程一激活就**立刻补发第一格**
       （见 act.c 的 AutoScrollThread），所以即时反馈来自我们自己的注入。
     · Caps（无修饰）：**倍数放大** —— 每格补发 (N-1) 格（N = WheelScrollMul）。
       物理格**放行**：它是"加强"而不是"替换"，靠的就是"系统滚一格 + 我们补几格"。

   为什么 Shift 排最前：它显式指定了"轴向"，比"滚多快"更具体。

   为什么用低级钩子而不是 Raw Input：**必须能认出"这个滚轮事件是我们自己
   注入的"**。Raw Input（RIDEV_INPUTSINK）拿不到"注入"标记，放大后的滚轮会
   再触发一次 WM_INPUT → 再放大 → 无限放大；MSLLHOOKSTRUCT.flags 的
   LLMHF_INJECTED 正是为这个场景准备的，低级钩子路线才能干净地过滤掉自己。

   代价是：这个回调落在**全局鼠标输入的关键路径**上（每一次鼠标移动都会
   进来一次），所以回调里只做几次比较然后 PostMessage，绝不在这里注入、
   也不做任何系统查询 —— 连 GetAsyncKeyState 都不能调（会明显加剧鼠标卡顿）。
   "C 是否按住"直接读键盘钩子已经维护好的 g_cMod；"是否增强模式"读
   ModeDown（就是把位图与零比一下，几次内存访问，不是系统调用）。
   注入一律在别的线程做（main.c 只投递，act.c 的专用通道执行）。
   注：这也意味着主线程若被长时间占住会拖慢鼠标输入 —— 这正是"动作发送
   移到执行线程"（act.c）要解决的问题，两者是同一根因的两个面。 */
static HHOOK g_mouseHook = NULL;

static LRESULT CALLBACK LowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode != HC_ACTION) return CallNextHookEx(g_mouseHook, nCode, wParam, lParam);
    s_lastMouseTick = GetTickCount64();     /* 开场快照"钩子有没有在收"用，见文件头 */
    s_mouseEvents++;
    const MSLLHOOKSTRUCT* m = (const MSLLHOOKSTRUCT*)lParam;
    /* 自己注入的事件一律放行：既不能让它们再触发一次逻辑，也不能让它们
       "打断持续滚动"（放大/持续滚动都在注入滚轮）。 */
    if (!m || (m->flags & LLMHF_INJECTED))
        return CallNextHookEx(g_mouseHook, nCode, wParam, lParam);

    /* 拖拽窗口（Caps+左键）进行中：移动只更新落点并**照常放行** —— 目标程序
       没收到按下的左键，一次鼠标移动对它是无害的；按键则按配对规则吞掉；
       其余鼠标事件（右键/中键/滚轮）不参与拖拽，原样放行。 */
    if (DragActive()) {
        if (wParam == WM_MOUSEMOVE) {
            DragMove(m->pt);
            return CallNextHookEx(g_mouseHook, nCode, wParam, lParam);
        }
        if (wParam == WM_LBUTTONUP) {
            DragEnd();
            g_dragSwallowUp = FALSE;
            return 1;
        }
        return CallNextHookEx(g_mouseHook, nCode, wParam, lParam);
    }

    /* 移动是这里最热的事件（每次移动都进来）：第一个分支就放行，别为它多花比较。 */
    if (wParam == WM_MOUSEMOVE)
        return CallNextHookEx(g_mouseHook, nCode, wParam, lParam);

    if (wParam == WM_LBUTTONDOWN) {
        /* Caps + 左键 = 拖动当前窗口（判定与执行都在 drag.c；接管成功就吞掉
           这次按下 —— 目标程序收不到它，拖动期间也就不会有"选中/拖拽"副作用）。
           判定在这里做（含黑名单），是因为吞不吞必须**现在**决定：事后发现
           该放行就来不及了（down 已经没了）。 */
        const BOOL drag = (!g_state.paused && g_cMod && DragBegin(m->pt));
        g_dragSwallowUp = drag;
        /* 和弦期间按了鼠标键 -> 本次 Caps 会话"做过事"，松手不该再切输入法；
           Shift+点击 也不是"单击 Shift"。两者的判定都只是几次内存写。 */
        if (g_cMod) s_capsUsed = TRUE;
        s_shiftArmed = FALSE;
        /* 左键按下本身就是"用户的新输入"：不管这次有没有开始拖拽，
           持续滚动都要打断 —— 不能因为新功能把这条旧语义丢掉。 */
        ActAutoScrollInterrupt("鼠标键", (int)wParam);
        if (drag) return 1;
    } else if (wParam == WM_LBUTTONUP) {
        /* 拖拽期间 Caps 先松了（DragEnd 已提前结束拖拽）：这次 up **仍要吞** ——
           down 是我们吞掉的，把 up 放过去就等于给目标程序留一个"一直按着"的
           左键。真的没在拖（down 也没吞）时这个标志本就是假，直接放行。 */
        if (g_dragSwallowUp) {
            g_dragSwallowUp = FALSE;
            return 1;
        }
    }

    if (wParam == WM_MOUSEWHEEL || wParam == WM_MOUSEHWHEEL) {
        BOOL vert  = (wParam == WM_MOUSEWHEEL);
        int  delta = (int)(short)HIWORD(m->mouseData);   /* 高字是滚轮增量 */
        BOOL chord = (!g_state.paused && g_cMod);        /* 和弦（Caps）还按着吗 */
        /* 横向接管的判据：只有**纵向轴**才谈得上"Shift 把它改成横向"（横向轴本来
           就是横向，不需要再翻一次）。倍数 0 = 该组合已被配置关闭 -> 不接管，
           让它退回下面的纵向语义（旧承诺）。 */
        int  hmul = (chord && vert && g_shiftMod) ? CfgInt(CFG_WHEEL_HSCROLL_MUL) : 0;
        BOOL shiftToH = (hmul > 0);

        /* 记录模式下的现场：**只记物理事件**（注入的在上面就放行了），所以不会被
           持续滚动自己的注入刷屏。排查"滚一下就停"时它与 act.c 的
           "持续滚动：终止（…）"那行配对看：这一行说明"滚轮送来了什么"（轴 / 增量 /
           当时的修饰状态），那一行说明"钩子把它判成了什么"。delta=0 的占位帧
           与横向轴都要记 —— 它们正是最容易被漏掉的两类。 */
        if (g_recording.load())
            CapLog("  滚轮 %s delta=%d paused=%d caps=%d enh=%d shift=%d",
                   vert ? "纵" : "横", delta, (int)g_state.paused, (int)g_cMod,
                   (int)ModeDown(MODE_ENHANCE), (int)g_shiftMod);

        /* 按住 Caps 滚了滚轮 -> 本次和弦"做过事"（放大 / 持续 / 横向哪条路都算），
           松开 Caps 不该再切输入法。 */
        if (chord && delta != 0) s_capsUsed = TRUE;

        /* ★ **唯一的"控制杆"**：Caps + 增强修饰键（默认 Alt）按着时的滚轮。
           滚轮此时不是滚动器而是控制杆：同向滚 = 逐档调速（不再多滚一格）、
           反向滚 = 终止并把速度清零（都在 act.c 判定）。所以这一段**一律不打断**，
           并把这一格吞掉（返回 1，滚轮完全由我们接管，不会没反馈：通道一激活就
           立刻补发第一格，见 act.c）。

           判据必须盖住**整个手势**，不能只看纵向轴：横向轴（触控板双指滑动会同时
           报两个轴、倾斜滚轮也会）与 delta=0 的占位帧都是"这只手正在做的事"。
           ★ 它们过去会一路落到最后的"新输入 -> 打断"上，把刚启动的滚动当场掐掉 ——
           与"按住 Caps+Alt 滚一下就停"的症状完全吻合，是本轮改动的另一个怀疑对象
           （与"自动重复"并列，两者都靠 act.c 的终止日志才能坐实是哪一个）。 */
        if (chord && !shiftToH && ModeDown(MODE_ENHANCE)) {
            if (vert && delta != 0)
                PostMessageW(g_mainWnd, WM_WHEEL_ENH, (WPARAM)delta, 0);
            return 1;
        }

        if (shiftToH) {
            /* Caps + Shift + 滚轮 = **横向滚动**（Shift 决定轴向）。
               这一格必须**吞掉**：物理滚轮送出的是纵向事件，放行就会变成
               "横一下、纵一下"的混滚。吞掉之后横向完全由我们注入，倍数 1 也就
               恰好等于一次标准横向滚动。
               横向滚动是"另一个动作"，不是持续滚动的控制杆 -> 打断。 */
            if (delta != 0) {
                PostMessageW(g_mainWnd, WM_WHEEL_HACCEL, (WPARAM)delta, (LPARAM)hmul);
                ActAutoScrollInterrupt("横向滚轮", delta);
            }
            return 1;
        }

        /* 普通（只按住 C）：快速滚动 N 倍 —— 见 main.c 的 WM_WHEEL_ACCEL。
           物理格不吞（它是"加强"，不是"替换"）。
           ★ 例外：**正按着一个 Hyper 键**（懒按下，见 send.c）时三键是按着的，
           物理格必须也吞 —— 它带着 RShift 到达目标会被当成横向/缩放手势
           （浏览器 Shift+滚轮 = 横向）。吞掉之后 mul 格全部由滚轮通道摘着
           三键注入（act.c 的 full 变体），总滚动量不变。
           注意这个状态在一次滚动手势里会变（按住 Hyper 键 -> 抬起），所以
           "这一格吞没吞"必须随消息带走，不能交给下游再判一次。 */
        if (vert && chord && delta != 0) {
            int mul = CfgInt(CFG_WHEEL_SCROLL_MUL);
            if (mul > 1) {
                BOOL swallow = SendHyperLive();
                PostMessageW(g_mainWnd, WM_WHEEL_ACCEL, (WPARAM)delta,
                             (LPARAM)(mul | (swallow ? WM_WHEEL_ACCEL_FULL : 0)));
                if (swallow) return 1;
            }
        }

        /* 走到这里的滚轮都不是控制杆（横向 / 放大 / 横滚轮 / 没按 Caps 的普通滚轮）
           -> 按"用户的新输入"打断持续滚动（用户明确要的："只有在按住 Caps+Alt 时
           同向滚动才是调速，没按住时直接打断"）。
           delta=0 的滚轮不带任何信息（部分驱动与触控板会发占位帧），不算输入 ——
           否则它就是个"什么都滚不动、却把滚动停掉"的隐形杀手。 */
        if (delta != 0) ActAutoScrollInterrupt("滚轮", delta);
    } else if (wParam == WM_RBUTTONDOWN ||
               wParam == WM_MBUTTONDOWN || wParam == WM_XBUTTONDOWN) {
        /* 鼠标键按下也算"任意键"（用户明确要的"包含鼠标"）。
           抬起不算 —— 那是按下动作的收尾，不是新动作。
           左键不在这里：它有自己的语义（Caps+左键 = 拖动窗口，见 DragBegin）。 */
        ActAutoScrollInterrupt("鼠标键", (int)wParam);
        if (g_cMod) s_capsUsed = TRUE;
        s_shiftArmed = FALSE;
    }

    return CallNextHookEx(g_mouseHook, nCode, wParam, lParam);
}

BOOL HookInstall(void) {
    g_hook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc,
                               GetModuleHandleW(NULL), 0);
    if (!g_hook) return FALSE;
    /* 滚轮加速的鼠标钩子装不上不影响主映射，降级即可（托盘会显示出来） */
    g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, LowLevelMouseProc,
                                    GetModuleHandleW(NULL), 0);
    return TRUE;
}

void HookUninstall(void) {
    if (g_mouseHook) { UnhookWindowsHookEx(g_mouseHook); g_mouseHook = NULL; }
    if (g_hook) { UnhookWindowsHookEx(g_hook); g_hook = NULL; }
}

BOOL HookMouseAvailable(void) { return g_mouseHook != NULL; }

/* 上次自动屏蔽判定结果（[AutoDisable] 名单里的程序是否在前台）。
   托盘提示重建（explorer 重启后补提示）需要读它 —— 那份提示内容由
   "暂停 / 记录中 / 自动屏蔽 / 滚轮可用"共同决定，缺一个就恢复不出正确文案。
   只在主线程读（s_autoDisabled 也是主线程通过 WM_AUTODISABLE 间接维护的
   判定结果，钩子回调与消息处理同在主线程，串行）。 */
BOOL HookAutoDisabled(void) { return s_autoDisabled; }
