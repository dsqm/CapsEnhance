/* ================= 窗口大小记忆：纯模型 + 纯存储 =================
   ★ 这个文件刻意**只依赖 Win32 文件 API 与 RECT**：不碰 toast、不碰窗口、
   不碰 cap.h 的全局状态。理由有两条：
     1. `settings.exe` 只链接 `settings.c + config.c + winsize_pick.c +
        winsize_store.c`，拿不到主程序的 toast / 动作状态；「窗口大小」设置页
        要读写同一张表，就必须有一个谁都能链的纯模块；
     2. 主程序侧的动作执行（winsize.c）要能单独被替换/测试，而"DIP 怎么换算、
        一行怎么解析"这些规则不该跟着窗口代码一起漂。
   于是这里只做三件事：DIP/位置比例 <-> 矩形、行解析/格式化、文件表的增删改查。

   数据口径：
     · 尺寸主口径是 **DIP**（96 DPI 逻辑像素）。跨设备时按 `MulDiv(dip, dpi, 96)`
       换成物理像素，13" 笔记本与 27" 4K 上的**物理观感**因此接近一致；
     · 位置是**视觉左上角**相对所在显示器工作区的千分比（8.3% = 83），
       还原时按当前工作区反算 —— 换分辨率后四周间隙等比缩放；
     · 一条记录还保留保存那一刻的现场快照：窗口所在屏
       DPI、是否最大化、窗口类名、该屏工作区。它们**目前不参与
       还原**，只是为了让记忆表可以直接看出"当时是在什么环境下存的"；
     · **不存窗口标题**（标题随文档变，存了也没有还原价值）。
   名字比较大小写不敏感（Windows 的程序名本来就不区分大小写）。 */
#ifndef WINSIZE_STORE_H
#define WINSIZE_STORE_H

#include <windows.h>

#define WINSIZE_NAME_MAX    64              /* exe 名（含结尾 0）                */
#define WINSIZE_CLASS_MAX   64              /* 窗口类名（含结尾 0）              */
#define WINSIZE_RATIO_SCALE 1000            /* 位置比例分母：千分比              */
#define WINSIZE_POS_LIMIT   20000           /* ±2000%（千分比）之外的数视为非法  */
#define WINSIZE_DIP_MAX     100000          /* DIP 尺寸的合理上限                */
#define WINSIZE_RAW_MAX     384             /* 损坏行原文上限（含结尾 0）        */

typedef struct {
    WCHAR     name[WINSIZE_NAME_MAX];       /* exe 名（文件里的键）              */
    int       left, top;                    /* 千分比：视觉左上角相对工作区      */
    int       wDip, hDip;                   /* 96 DPI 逻辑像素（还原尺寸主口径） */
    int       dpi;                          /* 保存时所在屏 DPI（快照）          */
    int       maximized;                    /* 保存时是否最大化（快照）          */
    WCHAR     cls[WINSIZE_CLASS_MAX];       /* 窗口类名（快照）                  */
    RECT      work;                         /* 保存时该屏工作区（快照）          */
    long long savedAt;                      /* Unix 秒                           */
    BOOL      broken;                       /* 名字在、值坏了：这条记录不可用     */
    WCHAR     raw[WINSIZE_RAW_MAX];         /* 损坏行的原始文本（写回时照抄）     */
} WinSizeEntry;

/* ---------- 纯几何（单测直接断言，不碰真实窗口） ---------- */
void WinSizeFromRect(const RECT* visual, const RECT* work, int dpi,
                     int* left, int* top, int* wDip, int* hDip);
                        /* 视觉矩形 + 工作区 + DPI -> 位置千分比 + DIP 尺寸；
                           left/top/wDip/hDip 任一可为 NULL；dpi <= 0 按 96 */
BOOL WinSizeToRect(const WinSizeEntry* e, const RECT* work, int dpi, RECT* visual);
                        /* DIP 尺寸 + 位置千分比 -> 视觉矩形。尺寸上限 = 工作区
                           的 95%，下限 = 100 DIP；位置再夹进工作区。返回 FALSE
                           表示数据不可用（宽/高 <= 0、work 尺寸 <= 0） */
void WinSizeClampIntoWork(RECT* r, const RECT* work);
void WinSizeKeepPosition(RECT* target, const RECT* current, const RECT* work);
                        /* 「只改尺寸」：target 的宽高不动，左上角取 current；
                           若因此超出工作区，只把必要的量挪回来（不重新居中） */
                        /* 把矩形夹进工作区（窗口比工作区大时保左上角可见） */

/* ---------- 表操作 ---------- */
const WCHAR* WinSizeStorePath(void);      /* exe 同目录的 WindowSizes.ini（静态缓冲） */
void WinSizeStoreInit(void);              /* 首次加载（重复调用无副作用）             */
int  WinSizeStoreCount(void);
const WinSizeEntry* WinSizeStoreGetAt(int index);
const WinSizeEntry* WinSizeStoreFind(const WCHAR* name); /* 大小写不敏感 */
BOOL WinSizeStorePut(const WinSizeEntry* e);
                        /* 整条写入：按 e->name 覆盖或追加；**savedAt 由 Put
                           填成当前 Unix 秒**（调用方传的值会被覆盖）。随后原子写盘 */
BOOL WinSizeStoreReplaceAll(const WinSizeEntry* entries, int n);
                        /* 整体替换内存里的表并**只写一次**盘（设置页保存用；
                           n = 0 等价于清空）。条目非法 / 写盘失败时内存回滚；
                          **savedAt 原样保留**（设置页要保住每条记录的保存时间） */
BOOL WinSizeStoreDeleteAt(int index);
BOOL WinSizeStoreClearAll(void);
void WinSizeStoreReloadIfChanged(void);   /* 文件大小/修改时间变了才重读 */
long long WinSizeNowUnix(void);

/* 最近一次 Put / Delete / Clear / ReplaceAll 的失败原因（只服务提示文案；
   成功时归 0）。 */
#define WINSIZE_ERR_OK   0
#define WINSIZE_ERR_FULL 1   /* 写盘内容超过 1MB 上限 */
#define WINSIZE_ERR_IO   2   /* 打开 / 写入 / 替换文件失败 / 条目非法 */
int  WinSizeStoreLastError(void);

#endif /* WINSIZE_STORE_H */