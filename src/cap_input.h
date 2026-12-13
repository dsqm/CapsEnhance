/* ================= cap_input：键位表 / 动作通道 / 钩子 / 发送 =================
   输入链路这一整条：谁把按键翻译成动作（keymap）、动作在哪里被执行
   （act.c 的三条车道）、钩子回调（hook.c）、以及唯一的按键出口（send.c）。
   本文件**只被 cap.h 包含**。 */
/* ---------- 键位映射（src/keymap.c） ----------
   两张声明式表：动作表（触发键 -> 动作 -> 目标键 + 属性标志）与
   修饰模式表（模式 <-> 激活键）。hook.c 与 main.c 只做查询，不再自带表。 */
void KeyMapInit(void);                  /* 启动时装配修饰激活键（配置优先） */
int  ActOfVk(int vk);                   /* 触发键 -> 动作；ACT_NONE = 不是触发键 */
int  ActOutVk(int act);                 /* 动作 -> 目标虚拟键；0 = 不发键（看标志） */
int  ActWordDir(int act);               /* 按词跳转动作 -> DIR_*；其余返回 -1 */
BOOL ActHasFlag(int act, unsigned flag);/* 动作是否带某属性标志 */
const char* ActName(int act);           /* 动作的可读名（仅诊断日志用，不做判定） */

int  ModeFindByVk(int vk);              /* vk 是哪个模式激活键；-1 = 不是 */
void ModeKeyEvent(int mode, int vk, BOOL down); /* 钩子线程：更新按住位图 */
/* 该模式此刻是否生效（任一激活键按住）。
   **这是"模式生效吗"的唯一判据** —— 和弦引擎开火快照（main.c 的 SnapMods）
   与鼠标钩子的滚轮语义判定（hook.c）都读它，两处必须同源。
   此前还有一份"本次和弦内按下过"的 pendMask 门闩，但它与按住位图同步置位、
   同步清除，恒等却单独被引擎复位清掉 —— 结果是"按住 Alt 不放再按 C，点按
   补齐失效"。两份状态只留一份，语义才不会分叉。 */
BOOL ModeDown(int mode);
void ModeResetAll(void);                /* 暂停/重启：清按住状态 */
int  ModeKeyCount(int mode);            /* 配置/测试用 */
int  ModeKeyAt(int mode, int i);
int  ModeKeysText(int mode, WCHAR* out, size_t cap); /* 拼 "Alt"（日志/测试） */

/* ---------- 动作执行线程（src/act.c） ----------
   把"会阻塞数百毫秒"的发送动作从主线程挪到专职线程，避免 WH_KEYBOARD_LL
   回调（跑在安装它的主线程上）被挡住 —— 详见 act.c 顶部说明。 */
typedef struct {
    int  act;       /* 要开火的动作（ACT_*）；ACT_NONE = 不开火  */
    int  fillAct;   /* 松手补齐的动作（ACT_*）；ACT_NONE = 不补齐 */
    BOOL enh;       /* 开火快照：增强模式（点按补齐到 3 次）      */
    BOOL shf;       /* 开火快照：选区模式（带 Shift）             */
    int  count;     /* fillAct 的已发送次数（补齐时用）           */
    BOOL keep;      /* 引擎复位（松开 C）时是否保留，见 act.c 的 ActClearKeepFill */
    HWND hwnd;      /* 开火快照：目标窗口（ACTF_OPENFOLDER / ACTF_PIN /
                        ACTF_PASTEPLAIN 用）。捕获时机必须与 enh/shf 一样是"按下
                        触发键的那一刻"（见 main.c 的 PostAct）：执行线程是异步的，
                        等它跑到时前台窗口可能已经换了；纯文本粘贴还拿它做注入前的
                        前台校验（粘错窗口比不粘更糟）。 */
    POINT pt;       /* 开火快照：光标屏幕坐标（ACTF_COPYTEXT / ACTF_WINSIZE 用）。
                       同样必须在按下那一刻取：用户按下 Caps+C 之后手一抖，光标就
                       不在他想复制的那个字上了；窗口大小动作则由这个点决定"指的是
                       哪个窗口"。执行线程是异步的，现读会读到已经挪走的光标。 */
    ULONGLONG postTick; /* 投递时刻（GetTickCount64）：诊断打点用，不参与判定 */
} ActJob;

BOOL ActStart(void);              /* 启动执行线程；失败返回 FALSE（退回同步） */
void ActStop(void);               /* 停止并等当前动作结束（退出/重启用）      */
void ActPost(const ActJob* job);  /* 投递一次动作（FIFO）                     */
void ActClear(void);              /* 丢弃未开始的请求（引擎复位）             */
void ActClearKeepFill(void);      /* 同上，但保留"松手补齐"类请求             */
int  ActInFlight(void);           /* 队列中 + 正在执行的动作数                */
void ActDrain(void);              /* 等队列清空且当前动作结束                 */

/* ================= 持续滚动通道（act.c：独立状态 + 独立线程） =================
   **只有「Caps + 增强修饰键（默认 Alt） + 滚轮」走这里** —— 滚一下就一直滚，
   与滚轮是否还在动无关（`Caps+滚轮` 是另一回事：它只是瞬时倍数放大，走滚轮通道）。

     · 第一次滚 -> 启动，从 AutoScrollInterval 起步（阅读速度，最慢档）；
     · 同向再滚 -> 逐档提速（几何插值，见 act.c），**最快到 AutoScrollFastMs**；
     · 反向滚   -> 立即终止，并把速度**清零**（下次从最慢档重来）；
     · **松开 Caps / 松开修饰键都不再终止**（2026-09-11 改）：滚起来就能松手读；
     · 终止条件：反向滚、**用户任何新输入**（见下）、**超过 AUTOSCROLL_MAX_MS
       （10 分钟）**、以及暂停映射 / 退出 / 重启。
       超时是为了"人走开了也要能停"：松手之后没有任何输入进来时，它是最后一道闸。

   **什么才算"新输入"（2026-09-11 第二版：只有真的算新输入才打断）**：
     · 按键：**新按下**才算。系统自动重复（typematic）不算 —— 重复的 keydown 在
       按住任意键时都会源源不断，把它算成"新输入"，症状就是"滚一下就停"；
     · 鼠标键按下（左/右/中/X）—— 抬起不算；
     · 滚轮：**只有在没按着 Caps+增强修饰键时才打断**。按着和弦时滚轮是控制杆
       （横向轴、delta=0 的占位帧都算）—— 它们是同一个手势的一部分，不是新输入；
     · 鼠标移动不算（否则手一抖就停）。

   速度一律用"每格多少毫秒"表达，提速靠缩短间隔、不是"每拍补一撮"，所以不会抖。
   默认还开启 **平滑注入**：把一格拆成若干"小数刻度"、提高发数（见 act.c），
   手感接近触控板。
   主线程只投递"发生了一次滚轮"，状态机与注入都在本通道内，主线程不阻塞。
   速度两端（AutoScrollInterval / AutoScrollFastMs）各自独立配置，本通道不读
   WheelScrollMul（倍数量与时间量是两种量，不混用）。 */
void ActAutoScrollWheel(int delta);   /* 主线程：增强模式下的一次滚轮 */
void ActAutoScrollStop(void);         /* 立即终止（暂停 / 退出 / 重启 / 反向滚） */
/* 本次持续滚动是否"只发整格"（前台程序命中 [NoSmoothScroll] 名单）。
   由 ActAutoScrollWheel 在**启动那一刻**按前台程序判定一次并记住：判定要查
   前台进程名（OpenProcess），不能放在每拍的工作线程里，也没必要 —— 滚动
   期间换程序的场景不值得为它每拍付一次系统调用。
   对外暴露是为了可测（单测直接调它就能验证整格/小数刻度两条路）。 */
void ActAutoScrollSetNoSmooth(BOOL on);
BOOL ActAutoScrollNoSmooth(void);
/* 钩子线程：用户有新输入 -> 打断。why/detail 只用于**记录模式下的那行日志**
   （与全项目一致：日志文件只在 `C + \`` 记录期间生成）；要查"它为什么停了"，
   先开始记录再复现，日志里会写清是谁停的与细节（键码 / 滚轮增量 / 鼠标消息号）。 */
void ActAutoScrollInterrupt(const char* why, int detail);
BOOL ActAutoScrollActive(void);       /* 单测用 */
int  ActAutoScrollGear(void);         /* 单测用：当前速度档（1..总档数，未启动为 0） */
int  ActAutoScrollDir(void);          /* 单测用：+1 上滚 / -1 下滚 / 0 未启动 */
int  ActAutoScrollFastMs(void);       /* 单测用：最快档的毫秒/格（= AutoScrollFastMs） */
int  ActAutoScrollTick(void);         /* 单测用：当前速度（每格多少毫秒） */
int  ActAutoScrollBeat(void);         /* 单测用：本拍实际间隔(ms) */
int  ActAutoScrollDelta(void);        /* 单测用：本拍增量（带符号）；平滑模式 < 120（小数刻度） */
int  ActAutoScrollRemainMs(void);     /* 单测用：距离超时还剩多少毫秒（未启动 0） */
void ActAutoScrollTestSetMax(int ms); /* 单测用：缩短超时上限（<=0 回缺省 10 分钟） */

/* ---------- 钩子模块 ---------- */
extern HHOOK g_hook;
BOOL HookInstall(void);
void HookUninstall(void);
BOOL HookMouseAvailable(void); /* 滚轮加速用的鼠标钩子是否装上了（装不上不影响主映射） */
BOOL HookAutoDisabled(void);   /* [AutoDisable] 名单程序是否在前台（上次判定结果）—— 托盘提示重建用 */
/* 钩子「看到输入」的证据，给 main.c 的存活看门狗用：键盘与鼠标**分开**记，
   否则鼠标一动就把时间刷新了，"键盘钩子瞎了"永远看不出来（映射就是键盘）。
   时刻是 GetTickCount64（0 = 装上以后还没见过任何输入）；计数是自启动以来的
   HC_ACTION 次数（含注入、含我们会提前放行的输入 —— 与 GetLastInputInfo 同口径）。
   另有 HookLastInputTick()：两者的较大值，只用于"最近一次看到任何输入"。 */
ULONGLONG HookLastKeyTick(void);
ULONGLONG HookLastMouseTick(void);
LONGLONG  HookKeyEventCount(void);
LONGLONG  HookMouseEventCount(void);
/* 物理按键（不含注入）的计数与时刻，以及"最近一次物理 Caps 按下"。
   注入也走同一个钩子，所以总数涨了不代表用户的键进来了（虚拟机抓走键盘时正是
   如此）；物理计数长期为 0 才是"键根本没进来"的硬证据。CapsLock 变了而物理 Caps
   不在 3 秒内，说明那一下不是用户按的 Caps（虚拟机/远程桌面在同步锁定键状态）。 */
LONGLONG  HookKeyPhysCount(void);
ULONGLONG HookLastPhysKeyTick(void);
ULONGLONG HookLastPhysCapsDown(void);
/* 记一笔"这一次 Caps 的处理结果"，给看门狗判据①分类用：
   放行（反着按 / 暂停 / 自动屏蔽 / 我们注入的 CapsLock）-> CapsPassedNow()；
   吞掉（正常和弦首键）-> CapsSwallowedNow()。看门狗看到 CapsLock 变了就按最近一笔
   归类：放行 -> 预期不告警；吞掉 -> 真异常；都没见到 -> 外部改了状态（虚拟机同步）。 */
void CapsPassedNow(void);
void CapsSwallowedNow(void);
BOOL PhysKeyDown(int vk);   /* 真实（非注入）按键是否物理按住 —— 判断卡键用 */
BOOL PhysKeyObservedDown(int vk); /* 同上，但只认钩子亲眼见过的按下（g_phys==1）；
                                     启动播种的按住（==2）不算 —— 清卡键的重启语义用，见 send.c */
void PhysSeedFromLogical(void); /* 装钩子后：把当前已按下的键标记为"播种按住"（g_phys==2），见 hook.c 三态说明 */
void ModHoldReset(void);    /* 清"按住状态"（C / 真实 Shift / 模式门闩）—— 暂停、重启用 */

/* ---------- 发送/补齐 ---------- */
/* 开火快照（增强/选区模式、已发送次数）由调用方显式传入：实际执行发生在
   act.c 的工作线程上，不能再回头读主线程的 volatile 状态。 */
void SendActOnce(int act, BOOL shift);                          /* 发一次动作 */
void ReleaseFill(int act, BOOL enh, BOOL shift, int count);     /* 松手补齐：增强模式点按 -> 补到3 */

/* ---------- 按键发送模块（src/send.c） ----------
   所有模拟按键集中在这里：扩展键标志、逐条发送节奏、Shift/Ctrl 组合。
   之前 hook.c(SendClick) 与 nav.c(SendArrows/兜底) 各写一份，两边的
   缺陷也不一样（缺 KEYEVENTF_EXTENDEDKEY / Ctrl 提前抬起），统一后只修一处。 */
void SendKeyOnce(int vk, BOOL shift);        /* 单击一个键，shift 全程按住 */

/* SendArrows 的返回值：本次实际走了哪条路（决定上层要不要回读校验落点）。
   为什么要区分：MaxArrowSteps 超限后"改道发原生 Ctrl+方向"只是把跳转交给
   目标程序，落点由**它的**词切分决定 —— 实测 QQ(Chromium/ICU 词典) 的
   Ctrl+方向是 1~2 字一步，而我们按"连续汉字段"整段算，两者不一致时改道会
   把光标丢在段中间。所以改道那一次必须回读并按差额补足；而 OverStepMode=0
   的"只发一格"是既定的"跳一格即停"，不能补。 */
#define ARROW_SEND_STEPS   0   /* 逐格发完 n 步（可做丢键补正）              */
#define ARROW_SEND_HANDOFF 1   /* 改道成原生 Ctrl+方向：落点必须回读校验     */
#define ARROW_SEND_ONE     2   /* 超限且 OverStepMode=0：只发一格，不补正    */
int  SendArrows(int dir, int n, BOOL shift); /* n 个左/右箭头，返回 ARROW_SEND_* */
void SendArrowsStrict(int dir, int n, BOOL shift); /* 同上但绝不改道（补正专用） */
void SendArrowsRequestInterrupt(void);       /* 请求打断正在进行的逐格输出（主线程：钩子回调 / ActStop） */
BOOL SendArrowsWasInterrupted(void);         /* 刚刚那次逐格输出是否被打断 —— 补正阶段据此跳过：
                                                打断 = 和弦已经松手，再发箭头就是在用户松手之后注键 */
BOOL SendArrowsConflicts(int act);           /* act 是否与正在逐格输出的方向冲突 */
void SendNativeWordJump(int dir, BOOL shift);/* 原生 Ctrl(+Shift)+方向：按词跳转兜底 */
/* 纯文本粘贴的粘贴键（Caps+V，见 plainpaste.c）：一次 SendInput 批量发完
   「释放物理按住的修饰键 -> 粘贴键 -> 把修饰键按回去」。
   shiftInsert=TRUE 时发 Shift+Insert（控制台 / 终端系），否则 Ctrl+V。
   为什么必须批量：物理 Shift 还按着时单独发 Ctrl+V 会变成 Ctrl+Shift+V，多数
   程序直接不粘；一批注入内部不会插进物理输入（clippi 的做法）。 */
void SendPasteCombo(BOOL shiftInsert);
void SendWheelAccel(int delta, int mul);     /* 纵向放大：补发 (mul-1) 个同值刻度 */
int  SendWheelExtraCount(int mul);           /* 倍数 -> 补发格数（单测用） */
void SendWheelNotches(int delta, int n);     /* 补发 n 个同值刻度（持续滚动用） */
void SendWheelHNotches(int delta, int n);    /* 横向：n 个 ±120 刻度（Caps+Shift+滚轮） */
/* 同上两条，但 hurry=TRUE 时**跳过格间 2ms 间隔**。只给"队列已经积压"的情形用
   （判据在 act.c 的 WheelThread）：宁可让目标把几格合并成一条大 delta，也不能
   让队列越堆越深、最后整段被清掉。正常跟手滚动不会传 TRUE。 */
void SendWheelNotchesEx(int delta, int n, BOOL hurry);
void SendWheelHNotchesEx(int delta, int n, BOOL hurry);
#define WHEEL_STD_DELTA 120                  /* 标准滚轮刻度（WHEEL_DELTA） */
void SendClearStuckModifiers(BOOL protectSeededHolds);
/* 清卡键：① 注入记账无条件补抬 + ② 全VK扫描"逻辑按下且物理未按"（无论卡键
   是谁造成的，别的程序留下的也一并清）。protectSeededHolds=TRUE（启动用）时
   "启动播种的按住"也受保护；FALSE（重启/退出用）只保护钩子亲眼见过的按住。
   详见 send.c。 */

/* ---------- Hyper 透传（HyperPassthrough，默认关；语义见 send.c） ----------
   **懒按下**：按住 C 期间三键（RWin+RCtrl+RShift）不按，只有按下未映射键时
   才按、最后一个这类键抬起就抬。因为"键到达那一刻"的修饰键状态才决定它是不是
   Hyper+X，所以物理键必须被吞掉、由这里按顺序重放（hook.c 的 Hyper 分支）。
   已映射键的注入必须先摘掉这组修饰键 —— 否则注入的 ← 就是 Win+←（贴边）。
   状态由 send.c 的 HyperSyncLocked 统一决定（held == 有 Hyper 键按着 && 无突发
   在发键），Suspend/Resume 只是**计数**，调用方不需要配对记账。 */
BOOL SendHyperKeyDown(int vk);   /* 重放未映射键的按下（钩子线程）。FALSE = 现在 arm 不了，
                                    调用方把这一对 down/up 都吞掉 */
void SendHyperKeyUp(int vk);     /* 重放抬起；最后一个键抬起时三键跟着抬 */
void SendHyperKeyRepeat(int vk); /* 系统自动重复：转发一条 down（三键已按着） */
BOOL SendHyperLive(void);        /* 三键此刻真按着且配置开启（滚轮整格注入的判据） */
void SendHyperSuspend(void);     /* 发键突发前摘三键（可跨线程嵌套） */
void SendHyperResume(void);      /* 突发结束；全部突发都结束后才按回 */
void SendHyperReset(void);       /* 收尾：计数归零并抬起三键（暂停/重启、ActStop） */

/* ---------- 超级复制（src/textgrab.c） ----------
   Caps+C 的取词入口。**只在动作执行线程上调用**：UIA / MSAA 的跨进程查询
   最长可卡数百毫秒，跑在主线程（钩子宿主）上就是全局输入卡顿 + 钩子被系统
   摘掉。内部自带总预算（见 textgrab.c 的 TG_TOTAL_BUDGET_MS）。 */
void TextGrabRun(POINT pt);

/* ---------- 纯文本粘贴（src/plainpaste.c） ----------
   Caps+V 的入口。**只在动作执行线程上调用**：要抢全局剪贴板（OpenClipboard
   重试 10×20ms）并注入全局按键，都是钩子宿主线程上不能做的阻塞。
   target 是开火那一刻的前台窗口（ActJob.hwnd）；内部在写剪贴板前后各校验一次
   前台仍是它 —— 用户切了窗就什么都不做（静默失败，只在记录模式写一行日志）。
   失败一律不打扰：没有文本 / 剪贴板被占用 / 目标权限更高 / 前台是桌面壳。 */
void PlainPasteRun(HWND target);
