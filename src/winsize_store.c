/* ================= 窗口大小记忆：纯模型 + 纯存储 =================
   见 winsize_store.h 顶部的分层理由。本文件只碰 RECT 与 Win32 文件 API，
   不包含 cap.h，也不认识 toast/窗口/钩子 —— 所以主程序与设置程序共用同一份
   规则，单测也能直接 include 本文件（test_winsize.c）。

   文件格式（exe 同目录 WindowSizes.ini，**一段 + 一行一条**）：
     ; CapsEnhance 窗口大小记忆
     ; 每行一条，12 个字段按下面的顺序，逗号分隔：
     ;   程序名 = 左%, 上%, 宽DIP, 高DIP, DPI, 最大化, 类名, 工作区l:t:r:b, 保存时间
     ; 左/上是视觉左上角相对工作区的百分比（一位小数）；
     ; 宽/高 DIP 是 96 DPI 逻辑像素；
     ; DPI、最大化、类名、工作区都是保存时的现场快照（目前不参与还原）；
     ; 工作区四个数内部用冒号分隔，避免和外层逗号打架；时间是 Unix 秒。
     [WindowSize]
     chrome.exe = 8.3,4.2,1200,800,2100,1400,175,0,Chrome_WidgetWin_1,\\.\DISPLAY1,0:0:2560:1516,1765432100

   ★ 字段的数量与顺序**只以 FormatEntryLine / ParseEntryLine 为准**（这里是格式的
     唯一事实来源）；以后加维度只在行尾追加，读侧取前 12 个、多余忽略。

   读写上的几条硬约定（都写在实现旁边，便于以后改的时候不踩）：
     · 读：容忍 UTF-8 BOM、CRLF/LF、空行与 `;` 注释、段名大小写；
       `[WindowSize]` 之外的段忽略，段内不认旧的分节格式（`[程序名]` 那套
       整段读不到就是空表）；**坏行逐条跳过**，不因为一条坏数据丢掉整张表；
       名字 = 值里**至少 12 个逗号分隔字段**才收，多于 12 个的部分忽略。
       文件超过 1MB 视为损坏（空表）。
     · 写：原子写（.tmp + MoveFileExW），保留文件头注释；超过 1MB 失败。
     · 位置用整数千分比 + MulDiv，落盘才转成"百分比、一位小数"。 */
#include "winsize_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define WINSIZE_FILE_MAX (1024 * 1024)   /* 1MB：读/写的硬上限 */
#define WINSIZE_FIELDS     9             /* 一行至少要有这么多字段 */
#define WINSIZE_SPLIT_MAX  16            /* 分隔时最多记这么多段（够判 >=12） */

static WCHAR        s_path[MAX_PATH];
static BOOL         s_pathReady = FALSE;
static WinSizeEntry* s_entries = NULL;
static int          s_count = 0;
static int          s_cap = 0;
static BOOL         s_loaded = FALSE;
static int          s_lastErr = WINSIZE_ERR_OK;

/* 文件指纹：大小 + 最后写入时间。两者都相同才认为"没变"。 */
static BOOL     s_stampValid = FALSE;
static LONGLONG s_stampSize = 0;
static FILETIME s_stampTime;

/* ---------- 小工具 ---------- */

static void SetErr(int e) { s_lastErr = e; }
int WinSizeStoreLastError(void) { return s_lastErr; }

long long WinSizeNowUnix(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER u;
    u.LowPart  = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    /* 1601-01-01 到 1970-01-01 之间的 100ns 数 */
    return (long long)((u.QuadPart - 116444736000000000ULL) / 10000000ULL);
}

const WCHAR* WinSizeStorePath(void) {
    if (s_pathReady) return s_path;
    s_path[0] = 0;
    WCHAR exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) { s_pathReady = TRUE; return s_path; }
    WCHAR* slash = wcsrchr(exe, L'\\');
    if (!slash) { s_pathReady = TRUE; return s_path; }
    *(slash + 1) = 0;
    _snwprintf_s(s_path, MAX_PATH, _TRUNCATE, L"%sWindowSizes.ini", exe);
    s_pathReady = TRUE;
    return s_path;
}

static BOOL StatFile(LONGLONG* size, FILETIME* ftime) {
    const WCHAR* p = WinSizeStorePath();
    if (!p || !p[0]) return FALSE;
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(p, GetFileExInfoStandard, &d)) return FALSE;
    ULARGE_INTEGER u;
    u.LowPart  = d.nFileSizeLow;
    u.HighPart = d.nFileSizeHigh;
    if (size)  *size  = (LONGLONG)u.QuadPart;
    if (ftime) *ftime = d.ftLastWriteTime;
    return TRUE;
}

static BOOL SameStamp(LONGLONG size, const FILETIME* ftime) {
    return s_stampValid && s_stampSize == size
        && s_stampTime.dwLowDateTime == ftime->dwLowDateTime
        && s_stampTime.dwHighDateTime == ftime->dwHighDateTime;
}

static void RememberStamp(LONGLONG size, const FILETIME* ftime) {
    s_stampSize  = size;
    s_stampTime  = *ftime;
    s_stampValid = TRUE;
}

static void ClearEntries(void) {
    free(s_entries);
    s_entries = NULL;
    s_count = 0;
    s_cap = 0;
}

/* 追加/替换用：容量不够就翻倍。返回 FALSE = 内存不足。 */
static BOOL Reserve(int need) {
    if (need <= s_cap) return TRUE;
    int cap = s_cap ? s_cap : 32;
    while (cap < need) cap *= 2;
    WinSizeEntry* p = (WinSizeEntry*)realloc(s_entries, (size_t)cap * sizeof(WinSizeEntry));
    if (!p) return FALSE;
    s_entries = p;
    s_cap = cap;
    return TRUE;
}

static int FindIndex(const WCHAR* name) {
    if (!name) return -1;
    for (int i = 0; i < s_count; i++)
        if (_wcsicmp(s_entries[i].name, name) == 0) return i;
    return -1;
}

/* ---------- 纯几何 ---------- */

void WinSizeFromRect(const RECT* visual, const RECT* work, int dpi,
                     int* left, int* top, int* wDip, int* hDip) {
    if (!visual || !work) return;
    const int ww = (int)(work->right - work->left);
    const int wh = (int)(work->bottom - work->top);
    if (dpi <= 0) dpi = 96;
    if (left)
        *left = (ww > 0) ? MulDiv((int)(visual->left - work->left), WINSIZE_RATIO_SCALE, ww) : 0;
    if (top)
        *top  = (wh > 0) ? MulDiv((int)(visual->top - work->top), WINSIZE_RATIO_SCALE, wh) : 0;
    if (wDip)
        *wDip = MulDiv((int)(visual->right - visual->left), 96, dpi);
    if (hDip)
        *hDip = MulDiv((int)(visual->bottom - visual->top), 96, dpi);
}

BOOL WinSizeToRect(const WinSizeEntry* e, const RECT* work, int dpi, RECT* visual) {
    if (!e || !work || !visual) return FALSE;
    const int ww = (int)(work->right - work->left);
    const int wh = (int)(work->bottom - work->top);
    if (ww <= 0 || wh <= 0) return FALSE;
    if (dpi <= 0) dpi = 96;

    /* 1. 尺寸：DIP -> 物理像素 */
    int w = MulDiv(e->wDip, dpi, 96);
    int h = MulDiv(e->hDip, dpi, 96);
    if (w <= 0 || h <= 0) return FALSE;

    /* 2. 尺寸夹紧：上限 = 工作区 95%；下限 = 100 DIP（不是工作区百分比 ——
          那会把计算器这种本来就小的窗口强行撑大）。 */
    int maxW = ww * 95 / 100;
    int maxH = wh * 95 / 100;
    if (maxW < 1) maxW = 1;
    if (maxH < 1) maxH = 1;
    if (w > maxW) w = maxW;
    if (h > maxH) h = maxH;
    int minDim = MulDiv(100, dpi, 96);
    if (minDim < 1) minDim = 1;
    if (w < minDim) w = minDim;
    if (h < minDim) h = minDim;

    /* 3. 位置：视觉左上角按工作区千分比 */
    int x = work->left + MulDiv(e->left, ww, WINSIZE_RATIO_SCALE);
    int y = work->top  + MulDiv(e->top,  wh, WINSIZE_RATIO_SCALE);

    /* 4. 整窗夹进工作区（保证整窗可见）；工作区比窗还小时保左上角 */
    int xmax = work->right - w;
    int ymax = work->bottom - h;
    if (xmax < work->left) xmax = work->left;
    if (ymax < work->top)  ymax = work->top;
    if (x < work->left) x = work->left;
    if (x > xmax)       x = xmax;
    if (y < work->top)  y = work->top;
    if (y > ymax)       y = ymax;

    visual->left   = x;
    visual->top    = y;
    visual->right  = x + w;
    visual->bottom = y + h;
    return TRUE;
}

/* 「只改尺寸」：尺寸用 target 的，位置用 current 的；如果这样会让窗口超出
   工作区，就只挪必要的量回到工作区内（不重新居中、不回到记忆里的位置）。
   窗口比工作区还大时按左上角对齐 —— 与 WinSizeClampIntoWork 同一条兜底。 */
void WinSizeKeepPosition(RECT* target, const RECT* current, const RECT* work) {
    if (!target || !current || !work) return;
    const int w  = (int)(target->right - target->left);
    const int hh = (int)(target->bottom - target->top);
    int x = (int)current->left;
    int y = (int)current->top;
    if (x + w  > work->right)  x = (int)work->right  - w;
    if (y + hh > work->bottom) y = (int)work->bottom - hh;
    if (x < work->left) x = (int)work->left;
    if (y < work->top)  y = (int)work->top;
    target->left   = x;
    target->top    = y;
    target->right  = x + w;
    target->bottom = y + hh;
}

void WinSizeClampIntoWork(RECT* r, const RECT* work) {
    if (!r || !work) return;
    /* 四条边各自先夹进工作区；再保证 right >= left、bottom >= top。
       窗口比工作区还大时，钳不出更优解，但至少要落在工作区里（左上可见）。 */
    if (r->left   < work->left)   r->left   = work->left;
    if (r->left   > work->right)  r->left   = work->right;
    if (r->right  < work->left)   r->right  = work->left;
    if (r->right  > work->right)  r->right  = work->right;
    if (r->right  < r->left)      r->right  = r->left;

    if (r->top    < work->top)    r->top    = work->top;
    if (r->top    > work->bottom) r->top    = work->bottom;
    if (r->bottom < work->top)    r->bottom = work->top;
    if (r->bottom > work->bottom) r->bottom = work->bottom;
    if (r->bottom < r->top)       r->bottom = r->top;
}

/* ---------- 行解析 / 格式化 ---------- */

/* 解析一个"百分比、一位小数"的字段 -> 千分比整数。
   手工解析而不是 wcstod：浮点在不同机器上的舍入会漂，而这里的数值
   最终要参与 MulDiv 的整数往返。返回后 *end 指向字段结束处。 */
static BOOL ParsePct(const WCHAR* s, int* out, const WCHAR** end) {
    const WCHAR* p = s;
    while (*p == L' ' || *p == L'\t') p++;
    BOOL neg = FALSE;
    if (*p == L'+' || *p == L'-') { neg = (*p == L'-'); p++; }
    if (*p < L'0' || *p > L'9') return FALSE;

    long long whole = 0;
    while (*p >= L'0' && *p <= L'9') {
        whole = whole * 10 + (*p - L'0');
        if (whole > 1000000) return FALSE;   /* 明显越界，先挡住溢出 */
        p++;
    }
    int tenth = 0;
    if (*p == L'.') {
        p++;
        if (*p < L'0' || *p > L'9') return FALSE;
        tenth = *p - L'0';
        p++;
        /* 允许用户多写几位：按第二位四舍五入到一位小数 */
        if (*p >= L'0' && *p <= L'9') {
            if (*p >= L'5') tenth++;
            while (*p >= L'0' && *p <= L'9') p++;
            if (tenth >= 10) { tenth = 0; whole++; }
        }
    }
    long long v = whole * 10 + tenth;
    if (neg) v = -v;
    if (v > WINSIZE_POS_LIMIT || v < -WINSIZE_POS_LIMIT) return FALSE;
    *out = (int)v;
    if (end) *end = p;
    return TRUE;
}

/* 解析十进制整数，遇到非数字即停（逗号留给调用方判断）。 */
static BOOL ParseIntAt(const WCHAR* s, int* out, const WCHAR** end) {
    const WCHAR* p = s;
    while (*p == L' ' || *p == L'\t') p++;
    BOOL neg = FALSE;
    if (*p == L'+' || *p == L'-') { neg = (*p == L'-'); p++; }
    if (*p < L'0' || *p > L'9') return FALSE;
    long long v = 0;
    while (*p >= L'0' && *p <= L'9') {
        v = v * 10 + (*p - L'0');
        if (v > 100000000LL) return FALSE;
        p++;
    }
    *out = (int)(neg ? -v : v);
    if (end) *end = p;
    return TRUE;
}

/* 保存时间：非负十进制 Unix 秒，必须整段消费。 */
static BOOL ParseSavedAt(const WCHAR* s, long long* out) {
    const WCHAR* p = s;
    while (*p == L' ' || *p == L'\t') p++;
    WCHAR* endp = NULL;
    long long t = _wcstoi64(p, &endp, 10);
    if (!endp || endp == p) return FALSE;
    while (*endp == L' ' || *endp == L'\t') endp++;
    if (*endp != 0) return FALSE;
    if (t < 0) return FALSE;
    *out = t;
    return TRUE;
}

/* ---------- 字段切分（格式的唯一事实来源） ----------
   ★ 字段的数量与顺序只由本段的 SplitFields 调用顺序、ParseEntryLine 与
     FormatEntryLine 决定。加字段 = 在行尾追加，并把 WINSIZE_FIELDS 加一；
     读侧只取前 WINSIZE_FIELDS 个，多余的忽略。 */

typedef struct {
    const WCHAR* p;
    int          n;
} FieldSpan;

static void TrimSpan(FieldSpan* s) {
    while (s->n > 0 && (*s->p == L' ' || *s->p == L'\t')) { s->p++; s->n--; }
    while (s->n > 0 && (s->p[s->n - 1] == L' ' || s->p[s->n - 1] == L'\t')) s->n--;
}

/* 按逗号切成最多 maxN 段。返回值封顶 maxN —— 只用来判断"够不够 9 段"，
   多出来的段不记录、也不影响前面各段。 */
static int SplitFields(const WCHAR* v, FieldSpan* out, int maxN) {
    int n = 0;
    const WCHAR* start = v;
    for (;;) {
        const WCHAR* q = start;
        while (*q && *q != L',') q++;
        if (n < maxN) { out[n].p = start; out[n].n = (int)(q - start); }
        n++;
        if (*q == 0) break;
        start = q + 1;
        if (n >= maxN) return maxN;   /* 已经够多：后面全是"多余字段" */
    }
    return n;
}

static BOOL SpanToBuf(FieldSpan f, WCHAR* buf, int cap) {
    if (f.n <= 0 || f.n >= cap) return FALSE;
    memcpy(buf, f.p, (size_t)f.n * sizeof(WCHAR));
    buf[f.n] = 0;
    return TRUE;
}

static BOOL FieldToPct(FieldSpan f, int* out) {
    WCHAR buf[32];
    if (!SpanToBuf(f, buf, (int)_countof(buf))) return FALSE;
    const WCHAR* end = NULL;
    int v = 0;
    if (!ParsePct(buf, &v, &end)) return FALSE;
    while (*end == L' ' || *end == L'\t') end++;
    if (*end != 0) return FALSE;
    *out = v;
    return TRUE;
}

static BOOL FieldToInt(FieldSpan f, int* out) {
    WCHAR buf[32];
    if (!SpanToBuf(f, buf, (int)_countof(buf))) return FALSE;
    const WCHAR* end = NULL;
    int v = 0;
    if (!ParseIntAt(buf, &v, &end)) return FALSE;
    while (*end == L' ' || *end == L'\t') end++;
    if (*end != 0) return FALSE;
    *out = v;
    return TRUE;
}

static BOOL FieldToSavedAt(FieldSpan f, long long* out) {
    WCHAR buf[32];
    if (!SpanToBuf(f, buf, (int)_countof(buf))) return FALSE;
    return ParseSavedAt(buf, out);
}

/* 字符串字段：去掉两侧空白；空串合法（仍要有逗号占位）。 */
static BOOL FieldToString(FieldSpan f, WCHAR* out, int cap) {
    TrimSpan(&f);
    if (f.n >= cap) return FALSE;   /* 超长不截断：截断会让两条记录撞在一起 */
    if (f.n > 0) memcpy(out, f.p, (size_t)f.n * sizeof(WCHAR));
    out[f.n] = 0;
    return TRUE;
}

/* 工作区：`l:t:r:b`，四个整数缺一不可。 */
static BOOL FieldToRect(FieldSpan f, RECT* out) {
    WCHAR buf[96];
    if (!SpanToBuf(f, buf, (int)_countof(buf))) return FALSE;

    int v[4];
    const WCHAR* p = buf;
    for (int i = 0; i < 4; i++) {
        const WCHAR* end = NULL;
        if (!ParseIntAt(p, &v[i], &end)) return FALSE;
        p = end;
        while (*p == L' ' || *p == L'\t') p++;
        if (i < 3) {
            if (*p != L':') return FALSE;
            p++;
        } else if (*p != 0) {
            return FALSE;
        }
    }
    out->left   = v[0];
    out->top    = v[1];
    out->right  = v[2];
    out->bottom = v[3];
    return TRUE;
}

/* 一行：`名字 = 12 个字段`。顺序与 FormatEntryLine 一一对应；
   少于 12 段 / 任一必填非法 -> 整行 FALSE（由调用方逐行跳过）。 */
/* 值部分：9 个字段按固定顺序解析。任何一个非法就返回 FALSE —— 由调用方
   把整行降级成"损坏条目"（名字留下、原文保留），而不是把这个程序从表里抹掉。 */
static BOOL ParseValues(const FieldSpan* f, int nf, WinSizeEntry* e) {
    if (nf < WINSIZE_FIELDS) return FALSE;
    int n = 0;
    if (!FieldToPct(f[0], &e->left)) return FALSE;
    if (!FieldToPct(f[1], &e->top)) return FALSE;
    if (!FieldToInt(f[2], &n) || n <= 0 || n > WINSIZE_DIP_MAX) return FALSE;
    e->wDip = n;
    if (!FieldToInt(f[3], &n) || n <= 0 || n > WINSIZE_DIP_MAX) return FALSE;
    e->hDip = n;
    if (!FieldToInt(f[4], &n) || n < 0 || n > 10000) return FALSE;
    e->dpi = n;
    if (!FieldToInt(f[5], &n) || (n != 0 && n != 1)) return FALSE;
    e->maximized = n;
    if (!FieldToString(f[6], e->cls, WINSIZE_CLASS_MAX)) return FALSE;
    if (!FieldToRect(f[7], &e->work)) return FALSE;
    if (!FieldToSavedAt(f[8], &e->savedAt)) return FALSE;
    return TRUE;
}

/* 一行：`名字 = 9 个字段`。
   两种结果：
     · 值全部合法 -> 正常条目；
     · 名字能取出来、但值有毛病（字段不够 / 数字非法 / 工作区不是四段）——
       记为 **损坏条目**：名字留下、原文原样保存，还原时据此报警，写回时照抄。
       这样"文件坏了"不会伪装成"这个窗口没存过"。
   名字都取不出来的行（注释、段头、乱码、超长名字）仍然整行跳过。 */
static BOOL ParseEntryLine(const WCHAR* line, WinSizeEntry* out) {
    if (!line || !out) return FALSE;
    const WCHAR* p = line;
    while (*p == L' ' || *p == L'\t') p++;
    if (*p == 0 || *p == L';' || *p == L'[') return FALSE;

    const WCHAR* eq = wcschr(p, L'=');
    if (!eq) return FALSE;

    /* 名字：去掉两侧空白，长度 1..63（超长视为坏行，不截断 —— 截断会让
       两条不同的程序名撞成同一条记忆）。 */
    const WCHAR* ns = p;
    const WCHAR* ne = eq;
    while (ne > ns && (ne[-1] == L' ' || ne[-1] == L'\t')) ne--;
    size_t nlen = (size_t)(ne - ns);
    if (nlen == 0 || nlen >= WINSIZE_NAME_MAX) return FALSE;

    WinSizeEntry e;
    memset(&e, 0, sizeof(e));
    wcsncpy_s(e.name, WINSIZE_NAME_MAX, ns, nlen);

    FieldSpan f[WINSIZE_SPLIT_MAX];
    const int nf = SplitFields(eq + 1, f, WINSIZE_SPLIT_MAX);
    if (!ParseValues(f, nf, &e)) {
        /* 损坏条目：原文（去掉首尾空白）必须装得下，否则连"照抄"都做不到，
           只能当坏行跳过 —— 保留半行会让下一次读取把它读成另一条记录。 */
        const WCHAR* rs = line;
        while (*rs == L' ' || *rs == L'\t') rs++;
        size_t rl = wcslen(rs);
        while (rl > 0 && (rs[rl - 1] == L' ' || rs[rl - 1] == L'\t' ||
                          rs[rl - 1] == L'\r' || rs[rl - 1] == L'\n')) rl--;
        if (rl == 0 || rl >= WINSIZE_RAW_MAX) return FALSE;
        wcsncpy_s(e.raw, WINSIZE_RAW_MAX, rs, rl);
        e.broken = TRUE;
    }
    *out = e;
    return TRUE;
}

static void FormatPct(int v, WCHAR* out, int cap) {
    int neg = (v < 0);
    int a = neg ? -v : v;
    _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%s%d.%d",
                 neg ? L"-" : L"", a / 10, a % 10);
}

/* 一条 entry -> 一行文本（不含行尾）。返回长度，0 = 失败。
   损坏条目直接照抄原文（不尝试修复：用户手改的痕迹原样留着，等重新抓取覆盖）。
   字段顺序即文件格式（见 SplitFields 上方的说明）。 */
static int FormatEntryLine(const WinSizeEntry* e, WCHAR* out, int cap) {
    if (!e || !out || cap <= 0) return 0;
    if (e->broken) {
        size_t n = wcslen(e->raw);
        if (n == 0 || n >= (size_t)cap) return 0;
        wmemcpy(out, e->raw, n);
        out[n] = 0;
        return (int)n;
    }
    WCHAR l[16], t[16];
    FormatPct(e->left, l, (int)_countof(l));
    FormatPct(e->top,  t, (int)_countof(t));
    int n = _snwprintf_s(out, (size_t)cap, _TRUNCATE,
                         L"%s = %s,%s,%d,%d,%d,%d,%s,%ld:%ld:%ld:%ld,%lld",
                         e->name, l, t,
                         e->wDip, e->hDip, e->dpi, e->maximized,
                         e->cls,
                         (long)e->work.left, (long)e->work.top,
                         (long)e->work.right, (long)e->work.bottom,
                         e->savedAt);
    return (n > 0) ? n : 0;
}

/* ---------- 文件读 ---------- */

/* UTF-8 字节 -> 宽串（跳过 BOM）。失败时退回 CP_ACP：文件被别的编辑器
   用本地编码改过时，至少还能读出 ASCII 的程序名与数字。 */
static WCHAR* BytesToWide(const char* buf, int len) {
    if (len < 0) return NULL;
    const char* p = buf;
    int n = len;
    if (n >= 3 && (unsigned char)p[0] == 0xEF &&
        (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) {
        p += 3;
        n -= 3;
    }
    UINT cp = CP_UTF8;
    int wlen = MultiByteToWideChar(cp, 0, p, n, NULL, 0);
    if (wlen <= 0) {
        cp = CP_ACP;
        wlen = MultiByteToWideChar(cp, 0, p, n, NULL, 0);
    }
    if (wlen < 0) return NULL;
    WCHAR* w = (WCHAR*)malloc(((size_t)wlen + 1) * sizeof(WCHAR));
    if (!w) return NULL;
    if (wlen > 0 && MultiByteToWideChar(cp, 0, p, n, w, wlen) <= 0) {
        free(w);
        return NULL;
    }
    w[wlen] = 0;
    return w;
}

/* `[WindowSize]`（大小写不敏感）；`]` 之后只允许空白。 */
static BOOL IsWindowSizeSection(const WCHAR* line) {
    const WCHAR* p = line;
    while (*p == L' ' || *p == L'\t') p++;
    if (*p != L'[') return FALSE;
    p++;
    const WCHAR* e = wcschr(p, L']');
    if (!e) return FALSE;
    const WCHAR* t = e + 1;
    while (*t == L' ' || *t == L'\t') t++;
    if (*t != 0) return FALSE;
    while (e > p && (e[-1] == L' ' || e[-1] == L'\t')) e--;
    size_t n = (size_t)(e - p);
    WCHAR name[32];
    if (n >= _countof(name)) return FALSE;
    wcsncpy_s(name, _countof(name), p, n);
    return _wcsicmp(name, L"WindowSize") == 0;
}

static void LoadFromDisk(void) {
    ClearEntries();
    s_loaded = TRUE;
    s_lastErr = WINSIZE_ERR_OK;

    const WCHAR* path = WinSizeStorePath();
    LONGLONG size = 0;
    FILETIME ft;
    memset(&ft, 0, sizeof(ft));
    if (!path || !path[0] || !StatFile(&size, &ft)) {
        s_stampValid = FALSE;   /* 文件不存在：空表 */
        return;
    }
    RememberStamp(size, &ft);
    if (size <= 0 || size > WINSIZE_FILE_MAX) return;   /* >1MB：视为损坏 */

    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;

    char* buf = (char*)malloc((size_t)size);
    if (!buf) { CloseHandle(f); return; }
    DWORD got = 0;
    BOOL ok = ReadFile(f, buf, (DWORD)size, &got, NULL);
    CloseHandle(f);
    if (!ok) { free(buf); return; }

    WCHAR* w = BytesToWide(buf, (int)got);
    free(buf);
    if (!w) return;

    BOOL inSec = FALSE;
    WCHAR* p = w;
    while (*p) {
        WCHAR* line = p;
        while (*p && *p != L'\n') p++;
        if (*p == L'\n') { *p = 0; p++; }
        size_t len = wcslen(line);
        if (len > 0 && line[len - 1] == L'\r') line[--len] = 0;

        const WCHAR* q = line;
        while (*q == L' ' || *q == L'\t') q++;
        if (*q == 0 || *q == L';') continue;

        if (*q == L'[') {
            inSec = IsWindowSizeSection(line);
            continue;
        }
        if (!inSec) continue;

        WinSizeEntry e;
        if (ParseEntryLine(line, &e)) {
            if (Reserve(s_count + 1)) s_entries[s_count++] = e;
        }
        /* 坏行：跳过（不影响其它行） */
    }
    free(w);
}

void WinSizeStoreInit(void) {
    if (s_loaded) return;
    LoadFromDisk();
}

void WinSizeStoreReloadIfChanged(void) {
    if (!s_loaded) { LoadFromDisk(); return; }
    LONGLONG size = 0;
    FILETIME ft;
    memset(&ft, 0, sizeof(ft));
    if (!StatFile(&size, &ft)) {
        if (s_stampValid || s_count > 0) LoadFromDisk();   /* 文件被删了 */
        return;
    }
    if (SameStamp(size, &ft)) return;
    LoadFromDisk();
}

/* ---------- 文件写 ---------- */

/* 现有文件开头的注释块（连续的 `;` 注释与空行，遇到第一个非注释行停止）。
   返回长度（WCHAR 数），0 = 没有可保留的注释。 */
static int ReadHeaderBlock(WCHAR* out, int cap) {
    out[0] = 0;
    const WCHAR* path = WinSizeStorePath();
    LONGLONG size = 0;
    FILETIME ft;
    if (!path || !path[0] || !StatFile(&size, &ft) || size <= 0) return 0;
    if (size > 8192) size = 8192;

    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    char* buf = (char*)malloc((size_t)size);
    if (!buf) { CloseHandle(f); return 0; }
    DWORD got = 0;
    BOOL ok = ReadFile(f, buf, (DWORD)size, &got, NULL);
    CloseHandle(f);
    if (!ok) { free(buf); return 0; }
    WCHAR* w = BytesToWide(buf, (int)got);
    free(buf);
    if (!w) return 0;

    int n = 0;
    BOOL sawComment = FALSE;
    WCHAR* p = w;
    while (*p) {
        WCHAR* line = p;
        while (*p && *p != L'\n') p++;
        BOOL hadNL = (*p == L'\n');
        if (hadNL) { *p = 0; p++; }
        size_t len = wcslen(line);
        if (len > 0 && line[len - 1] == L'\r') line[--len] = 0;

        const WCHAR* q = line;
        while (*q == L' ' || *q == L'\t') q++;
        if (*q != L';' && *q != 0) break;   /* 第一个非注释行：头部结束 */
        if (*q == L';') sawComment = TRUE;

        int need = (int)len + 2;
        if (n + need >= cap) break;
        memcpy(out + n, line, len * sizeof(WCHAR));
        n += (int)len;
        out[n++] = L'\r';
        out[n++] = L'\n';
        if (!hadNL) break;
    }
    free(w);
    out[n] = 0;
    return sawComment ? n : 0;
}

static BOOL WriteAll(HANDLE f, const char* data, int len) {
    int off = 0;
    while (off < len) {
        DWORD wrote = 0;
        if (!WriteFile(f, data + off, (DWORD)(len - off), &wrote, NULL) || wrote == 0)
            return FALSE;
        off += (int)wrote;
    }
    return TRUE;
}

static BOOL SaveToDisk(void) {
    s_lastErr = WINSIZE_ERR_OK;
    const WCHAR* path = WinSizeStorePath();
    if (!path || !path[0]) { SetErr(WINSIZE_ERR_IO); return FALSE; }

    static const WCHAR kDefaultHeader[] =
        L"; CapsEnhance 窗口大小记忆\r\n"
        L"; 每行一条，12 个字段按下面的顺序，逗号分隔：\r\n"
        L";   程序名 = 左%, 上%, 宽DIP, 高DIP, DPI, 最大化, 类名, 工作区l:t:r:b, 保存时间\r\n"
        L"; 左/上是视觉左上角相对工作区的百分比（一位小数）；宽/高 DIP 是 96 DPI 逻辑像素；\r\n"
        L"; DPI、最大化、类名、工作区都是保存时的现场快照（目前不参与还原）；\r\n"
        L"; 工作区四个数内部用冒号分隔，避免和外层逗号打架；时间是 Unix 秒。\r\n";

    /* 预算：头 + 每条一行（名字 64 + 类名 64 + 数字与标点 ~320）。 */
    long long needCap = 1024LL + (long long)(s_count + 1) * (WINSIZE_NAME_MAX + WINSIZE_CLASS_MAX + 384);
    if (needCap > 4LL * 1024 * 1024) { SetErr(WINSIZE_ERR_FULL); return FALSE; }
    int cap = (int)needCap;
    WCHAR* text = (WCHAR*)malloc((size_t)cap * sizeof(WCHAR));
    if (!text) { SetErr(WINSIZE_ERR_IO); return FALSE; }

    int n = 0;
    WCHAR header[2048];
    int hn = ReadHeaderBlock(header, (int)_countof(header));
    if (hn > 0) {
        if (hn >= cap) { free(text); SetErr(WINSIZE_ERR_FULL); return FALSE; }
        memcpy(text, header, (size_t)hn * sizeof(WCHAR));
        n = hn;
    } else {
        int len = (int)wcslen(kDefaultHeader);
        if (len >= cap) { free(text); SetErr(WINSIZE_ERR_FULL); return FALSE; }
        memcpy(text, kDefaultHeader, (size_t)len * sizeof(WCHAR));
        n = len;
    }

    int sec = _snwprintf_s(text + n, (size_t)(cap - n), _TRUNCATE, L"[WindowSize]\r\n");
    if (sec < 0 || sec >= cap - n) { free(text); SetErr(WINSIZE_ERR_FULL); return FALSE; }
    n += sec;

    for (int i = 0; i < s_count; i++) {
        WCHAR line[WINSIZE_NAME_MAX + WINSIZE_CLASS_MAX + 384];
        int ln = FormatEntryLine(&s_entries[i], line, (int)_countof(line));
        if (ln <= 0) continue;
        /* 这一行 + CRLF + 结尾 0 都要装得下 */
        if (ln > cap - n - 3) { free(text); SetErr(WINSIZE_ERR_FULL); return FALSE; }
        memcpy(text + n, line, (size_t)ln * sizeof(WCHAR));
        n += ln;
        text[n++] = L'\r';
        text[n++] = L'\n';
    }
    text[n] = 0;

    /* UTF-8 + BOM（与 CapsEnhance.ini 同一写法；读侧也容忍没有 BOM 的文件）。 */
    int bytes = WideCharToMultiByte(CP_UTF8, 0, text, n, NULL, 0, NULL, NULL);
    if (bytes <= 0) { free(text); SetErr(WINSIZE_ERR_IO); return FALSE; }
    if (bytes + 3 > WINSIZE_FILE_MAX) { free(text); SetErr(WINSIZE_ERR_FULL); return FALSE; }

    char* out = (char*)malloc((size_t)bytes + 3);
    if (!out) { free(text); SetErr(WINSIZE_ERR_IO); return FALSE; }
    memcpy(out, "\xEF\xBB\xBF", 3);   /* UTF-8 BOM（用字符串字面量避开 char 截断告警） */
    WideCharToMultiByte(CP_UTF8, 0, text, n, out + 3, bytes, NULL, NULL);
    free(text);

    WCHAR tmp[MAX_PATH];
    if (_snwprintf_s(tmp, MAX_PATH, _TRUNCATE, L"%s.tmp", path) < 0) {
        free(out);
        SetErr(WINSIZE_ERR_IO);
        return FALSE;
    }

    HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) { free(out); SetErr(WINSIZE_ERR_IO); return FALSE; }

    BOOL ok = WriteAll(f, out, bytes + 3);
    CloseHandle(f);
    free(out);
    if (!ok) { DeleteFileW(tmp); SetErr(WINSIZE_ERR_IO); return FALSE; }

    if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp);
        SetErr(WINSIZE_ERR_IO);
        return FALSE;
    }

    LONGLONG size = 0;
    FILETIME ft;
    memset(&ft, 0, sizeof(ft));
    if (StatFile(&size, &ft)) RememberStamp(size, &ft);
    return TRUE;
}

/* ---------- 条目校验 ---------- */

static BOOL EntryValid(const WinSizeEntry* e) {
    if (!e) return FALSE;
    size_t len = wcsnlen(e->name, WINSIZE_NAME_MAX);
    if (len == 0 || len >= WINSIZE_NAME_MAX) return FALSE;
    /* 损坏条目：值不可用，但名字与原文必须完好（写回照抄）。 */
    if (e->broken) {
        size_t rl = wcsnlen(e->raw, WINSIZE_RAW_MAX);
        return rl > 0 && rl < WINSIZE_RAW_MAX;
    }
    if (e->left < -WINSIZE_POS_LIMIT || e->left > WINSIZE_POS_LIMIT) return FALSE;
    if (e->top  < -WINSIZE_POS_LIMIT || e->top  > WINSIZE_POS_LIMIT) return FALSE;
    if (e->wDip <= 0 || e->wDip > WINSIZE_DIP_MAX) return FALSE;
    if (e->hDip <= 0 || e->hDip > WINSIZE_DIP_MAX) return FALSE;
    /* 快照字段不参与还原，但落盘前仍要保证字符串有结尾、数值在合理范围，
       否则格式化会读越界或写出无法再读回的行。 */
    if (wcsnlen(e->cls, WINSIZE_CLASS_MAX) >= WINSIZE_CLASS_MAX) return FALSE;
    if (e->dpi < 0 || e->dpi > 10000) return FALSE;
    if (e->maximized != 0 && e->maximized != 1) return FALSE;
    return TRUE;
}

/* ---------- 表操作 ---------- */

int WinSizeStoreCount(void) {
    WinSizeStoreInit();
    return s_count;
}

const WinSizeEntry* WinSizeStoreGetAt(int index) {
    WinSizeStoreInit();
    if (index < 0 || index >= s_count) return NULL;
    return &s_entries[index];
}

const WinSizeEntry* WinSizeStoreFind(const WCHAR* name) {
    WinSizeStoreInit();
    int i = FindIndex(name);
    return (i >= 0) ? &s_entries[i] : NULL;
}

BOOL WinSizeStorePut(const WinSizeEntry* e) {
    WinSizeStoreInit();
    if (!EntryValid(e)) { SetErr(WINSIZE_ERR_IO); return FALSE; }

    WinSizeEntry ne = *e;
    ne.name[WINSIZE_NAME_MAX - 1] = 0;
    ne.savedAt = WinSizeNowUnix();     /* Put 统一刷新保存时间（见头文件约定） */

    int idx = FindIndex(ne.name);
    WinSizeEntry old;
    memset(&old, 0, sizeof(old));
    BOOL hadOld = FALSE;
    if (idx >= 0) {
        old = s_entries[idx];
        hadOld = TRUE;
        s_entries[idx] = ne;
    } else {
        if (!Reserve(s_count + 1)) { SetErr(WINSIZE_ERR_IO); return FALSE; }
        s_entries[s_count++] = ne;
    }

    if (!SaveToDisk()) {
        /* 回滚内存，保证"表里有的 = 文件里有的" */
        if (hadOld) s_entries[idx] = old;
        else s_count--;
        return FALSE;
    }
    return TRUE;
}

/* 整体替换：设置页把编辑好的整张表一次写下去，避免"清空 + 逐条 Put"产生
   N 次写盘（每次都是 .tmp + 替换，中途失败还会留下半张表）。
   先校验，再换内存、写一次盘；写失败就把内存回滚成原来的表。 */
BOOL WinSizeStoreReplaceAll(const WinSizeEntry* entries, int n) {
    WinSizeStoreInit();
    if (n < 0 || (n > 0 && !entries)) { SetErr(WINSIZE_ERR_IO); return FALSE; }
    for (int i = 0; i < n; i++) {
        if (!EntryValid(&entries[i])) { SetErr(WINSIZE_ERR_IO); return FALSE; }
    }

    WinSizeEntry* fresh = NULL;
    if (n > 0) {
        fresh = (WinSizeEntry*)malloc((size_t)n * sizeof(WinSizeEntry));
        if (!fresh) { SetErr(WINSIZE_ERR_IO); return FALSE; }
        memcpy(fresh, entries, (size_t)n * sizeof(WinSizeEntry));
    }

    WinSizeEntry* oldE = s_entries;
    int oldN = s_count, oldCap = s_cap;
    s_entries = fresh;
    s_count = n;
    s_cap = n;
    if (!SaveToDisk()) {
        s_entries = oldE;
        s_count = oldN;
        s_cap = oldCap;
        free(fresh);
        return FALSE;
    }
    free(oldE);
    return TRUE;
}

BOOL WinSizeStoreDeleteAt(int index) {
    WinSizeStoreInit();
    if (index < 0 || index >= s_count) return FALSE;
    for (int i = index; i + 1 < s_count; i++) s_entries[i] = s_entries[i + 1];
    s_count--;
    return SaveToDisk();
}

BOOL WinSizeStoreClearAll(void) {
    WinSizeStoreInit();
    ClearEntries();
    return SaveToDisk();
}