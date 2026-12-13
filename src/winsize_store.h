/* ================= 窗口大小记忆：纯模型 + 纯存储 =================
   ★ 这个文件刻意**只依赖 Win32 文件 API 与 RECT**：不碰 toast、不碰窗口、
   不碰 cap.h 的全局状态。理由有两条：
     1. `settings.exe` 只链接 `settings.c + config.c`，拿不到主程序的
        toast / 动作状态；将来的「窗口大小」设置页要读写同一张表，就必须
        有一个谁都能链的纯模块；
     2. 主程序侧的动作执行（winsize.c）要能单独被替换/测试，而"比例怎么算、
        一行怎么解析"这些规则不该跟着窗口代码一起漂。
   于是这里只做三件事：比例 <-> 矩形、行解析/格式化、文件表的增删改查。

   数据单位：ratio[4] = {左, 上, 右, 下}，以**目标显示器工作区**为基准的
   千分比整数（8.3% = 83）。用整数 + MulDiv 计算，避免浮点在不同机器上
   的舍入漂移；落盘时才写成"百分比、一位小数"的文本。
   名字比较大小写不敏感（Windows 的程序名本来就不区分大小写）。 */
#ifndef WINSIZE_STORE_H
#define WINSIZE_STORE_H

#include <windows.h>

#define WINSIZE_NAME_MAX   64    /* exe 名最大长度（含结尾 0）            */
#define WINSIZE_RATIO_SCALE 1000 /* 比例分母：千分比                      */
#define WINSIZE_RATIO_LIMIT 20000/* ±2000%（千分比）之外的数视为非法行    */

typedef struct {
    WCHAR      name[WINSIZE_NAME_MAX]; /* 程序 exe 名（如 chrome.exe）      */
    int        ratio[4];               /* 左,上,右,下（千分比，相对 rcWork）*/
    long long  savedAt;                /* Unix 秒；设置页按最近保存排序用    */
} WinSizeEntry;

/* ---------- 纯几何（单测直接断言，不碰真实窗口） ---------- */
void WinSizeRatioFromRect(const RECT* visual, const RECT* work, int ratio[4]);
                        /* 视觉矩形 + 工作区 -> 四条边距的千分比 */
void WinSizeRectFromRatio(const int ratio[4], const RECT* work, RECT* visual);
                        /* 千分比 + 工作区 -> 视觉矩形（与上面互逆） */
void WinSizeClampIntoWork(RECT* r, const RECT* work);
                        /* 把矩形整体夹进工作区（窗口比工作区大时保左上角） */

/* ---------- 行解析 / 格式化（读写与单测共用唯一实现） ---------- */
BOOL WinSizeParseLine(const WCHAR* line, WinSizeEntry* out);
                        /* 解析 `名字 = 左,上,右,下,保存时间`；段头/注释/空行/坏行
                           一律返回 FALSE（调用方逐行跳过，不因一条坏数据丢整张表） */
int  WinSizeFormatLine(const WCHAR* name, const int ratio[4], long long savedAt,
                       WCHAR* out, int cap);
                        /* 格式化成落盘文本（不含换行）；返回长度，0 = 失败 */

/* ---------- 表操作 ---------- */
const WCHAR* WinSizeStorePath(void);      /* exe 同目录的 WindowSizes.ini（静态缓冲） */
void WinSizeStoreInit(void);              /* 首次加载（重复调用无副作用）             */
int  WinSizeStoreCount(void);
const WinSizeEntry* WinSizeStoreGetAt(int index);
const WinSizeEntry* WinSizeStoreFind(const WCHAR* name); /* 大小写不敏感 */
BOOL WinSizeStorePut(const WCHAR* name, const int ratio[4]);
                        /* 有则覆盖（刷新 savedAt）、无则追加；随后原子写盘 */
BOOL WinSizeStoreReplaceAll(const WinSizeEntry* entries, int n);
                        /* 整体替换内存里的表并**只写一次**盘（设置页保存用；
                           n = 0 等价于清空）。条目非法 / 写盘失败时内存回滚 */
BOOL WinSizeStoreDeleteAt(int index);
BOOL WinSizeStoreClearAll(void);
void WinSizeStoreReloadIfChanged(void);   /* 文件大小/修改时间变了才重读 */
long long WinSizeNowUnix(void);

/* 最近一次 Put / Delete / Clear 的失败原因（只服务提示文案；成功时归 0）。 */
#define WINSIZE_ERR_OK   0
#define WINSIZE_ERR_FULL 1   /* 写盘内容超过 1MB 上限 */
#define WINSIZE_ERR_IO   2   /* 打开 / 写入 / 替换文件失败 */
int  WinSizeStoreLastError(void);

#endif /* WINSIZE_STORE_H */
