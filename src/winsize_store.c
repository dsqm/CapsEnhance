/* ================= 窗口大小记忆：纯模型 + 纯存储 =================
   见 winsize_store.h 顶部的分层理由。本文件只碰 RECT 与 Win32 文件 API，
   不包含 cap.h、不认识 toast/窗口/钩子 —— 所以主程序与将来的设置程序
   可以共用同一份规则，单测也能直接 include 本文件（test_winsize.c）。

   文件格式（exe 同目录 WindowSizes.ini）：
     ; CapsEnhance 窗口大小记忆
     ; 每行一条：程序名 = 左,上,右,下,保存时间
     ; 四个数是以目标显示器工作区为基准的百分比（一位小数）；保存时间是 Unix 秒。
     [WindowSize]
     chrome.exe = 8.3,4.2,8.3,11.1,1765432100

   读写上的几条硬约定（都写在实现旁边，便于以后改的时候不踩）：
     · 读：容忍 UTF-8 BOM、CRLF/LF、大小写段名、空行与 `;` 注释；
       **非法行逐行跳过**，不因为一条坏数据丢掉整张表；
       文件超过 1MB 直接视为损坏（不读，表为空）。
     · 写：原子写（.tmp + MoveFileExW 替换），保留文件头注释；
       超过 1MB 则失败（由调用方提示"记忆表已满"）。
     · 比例用整数千分比 + MulDiv，落盘才转成"百分比、一位小数"。 */
#include "winsize_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define WINSIZE_FILE_MAX (1024 * 1024)   /* 1MB：读/写的硬上限 */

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

void WinSizeRatioFromRect(const RECT* visual, const RECT* work, int ratio[4]) {
    if (!visual || !work || !ratio) return;
    int w = (int)(work->right - work->left);
    int h = (int)(work->bottom - work->top);
    LONG l = visual->left   - work->left;
    LONG t = visual->top    - work->top;
    LONG r = work->right    - visual->right;
    LONG b = work->bottom   - visual->bottom;
    ratio[0] = (w > 0) ? MulDiv((int)l, WINSIZE_RATIO_SCALE, w) : 0;
    ratio[1] = (h > 0) ? MulDiv((int)t, WINSIZE_RATIO_SCALE, h) : 0;
    ratio[2] = (w > 0) ? MulDiv((int)r, WINSIZE_RATIO_SCALE, w) : 0;
    ratio[3] = (h > 0) ? MulDiv((int)b, WINSIZE_RATIO_SCALE, h) : 0;
}

void WinSizeRectFromRatio(const int ratio[4], const RECT* work, RECT* visual) {
    if (!ratio || !work || !visual) return;
    int w = (int)(work->right - work->left);
    int h = (int)(work->bottom - work->top);
    int l = (w > 0) ? MulDiv(ratio[0], w, WINSIZE_RATIO_SCALE) : 0;
    int t = (h > 0) ? MulDiv(ratio[1], h, WINSIZE_RATIO_SCALE) : 0;
    int r = (w > 0) ? MulDiv(ratio[2], w, WINSIZE_RATIO_SCALE) : 0;
    int b = (h > 0) ? MulDiv(ratio[3], h, WINSIZE_RATIO_SCALE) : 0;
    visual->left   = work->left + l;
    visual->top    = work->top + t;
    visual->right  = work->right - r;
    visual->bottom = work->bottom - b;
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
    if (v > WINSIZE_RATIO_LIMIT || v < -WINSIZE_RATIO_LIMIT) return FALSE;
    *out = (int)v;
    if (end) *end = p;
    return TRUE;
}

BOOL WinSizeParseLine(const WCHAR* line, WinSizeEntry* out) {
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

    const WCHAR* v = eq + 1;
    for (int i = 0; i < 4; i++) {
        const WCHAR* next = NULL;
        if (!ParsePct(v, &e.ratio[i], &next)) return FALSE;
        v = next;
        while (*v == L' ' || *v == L'\t') v++;
        if (*v != L',') return FALSE;
        v++;
    }

    while (*v == L' ' || *v == L'\t') v++;
    WCHAR* endp = NULL;
    long long t = _wcstoi64(v, &endp, 10);
    if (!endp || endp == v) return FALSE;
    while (*endp == L' ' || *endp == L'\t') endp++;
    if (*endp != 0) return FALSE;
    if (t < 0) return FALSE;
    e.savedAt = t;

    *out = e;
    return TRUE;
}

static void FormatPct(int v, WCHAR* out, int cap) {
    int neg = (v < 0);
    int a = neg ? -v : v;
    _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%s%d.%d",
                 neg ? L"-" : L"", a / 10, a % 10);
}

int WinSizeFormatLine(const WCHAR* name, const int ratio[4], long long savedAt,
                      WCHAR* out, int cap) {
    if (!name || !*name || !ratio || !out || cap <= 0) return 0;
    WCHAR p0[16], p1[16], p2[16], p3[16];
    FormatPct(ratio[0], p0, 16);
    FormatPct(ratio[1], p1, 16);
    FormatPct(ratio[2], p2, 16);
    FormatPct(ratio[3], p3, 16);
    int n = _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%s = %s,%s,%s,%s,%lld",
                         name, p0, p1, p2, p3, savedAt);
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

static BOOL IsWindowSizeSection(const WCHAR* line) {
    const WCHAR* p = line;
    while (*p == L' ' || *p == L'\t') p++;
    if (*p != L'[') return FALSE;
    p++;
    const WCHAR* e = wcschr(p, L']');
    if (!e) return FALSE;
    size_t n = (size_t)(e - p);
    WCHAR name[32];
    if (n >= _countof(name)) return FALSE;
    wcsncpy_s(name, _countof(name), p, n);
    while (n > 0 && (name[n - 1] == L' ' || name[n - 1] == L'\t')) name[--n] = 0;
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
        if (*q == L'[') {
            inSec = IsWindowSizeSection(line);
            continue;
        }
        if (!inSec) continue;
        WinSizeEntry e;
        if (WinSizeParseLine(line, &e)) {
            if (Reserve(s_count + 1)) s_entries[s_count++] = e;
        }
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
        L"; 每行一条：程序名 = 左,上,右,下,保存时间\r\n"
        L"; 四个数是以目标显示器工作区为基准的百分比（一位小数）；保存时间是 Unix 秒。\r\n";

    /* 预算：头 + 每条一行（名字 64 + 数字与标点 ~80）。
       用 long long 算再卡上限，避免条数极端时 int 溢出。 */
    long long needCap = 512LL + (long long)(s_count + 1) * (WINSIZE_NAME_MAX + 96);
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
        WCHAR line[WINSIZE_NAME_MAX + 128];
        int ln = WinSizeFormatLine(s_entries[i].name, s_entries[i].ratio,
                                   s_entries[i].savedAt, line, (int)_countof(line));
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

BOOL WinSizeStorePut(const WCHAR* name, const int ratio[4]) {
    WinSizeStoreInit();
    if (!name || !*name || !ratio) return FALSE;
    if (wcslen(name) >= WINSIZE_NAME_MAX) return FALSE;
    for (int i = 0; i < 4; i++) {
        /* 越界比例写下去也会被读侧当坏行跳过，不如当场拒绝（设置页也走这里）。 */
        if (ratio[i] < -WINSIZE_RATIO_LIMIT || ratio[i] > WINSIZE_RATIO_LIMIT) {
            SetErr(WINSIZE_ERR_IO);
            return FALSE;
        }
    }

    WinSizeEntry e;
    memset(&e, 0, sizeof(e));
    wcsncpy_s(e.name, WINSIZE_NAME_MAX, name, _TRUNCATE);
    memcpy(e.ratio, ratio, sizeof(e.ratio));
    e.savedAt = WinSizeNowUnix();

    int idx = FindIndex(name);
    WinSizeEntry old;
    memset(&old, 0, sizeof(old));
    BOOL hadOld = FALSE;
    if (idx >= 0) {
        old = s_entries[idx];
        hadOld = TRUE;
        s_entries[idx] = e;
    } else {
        if (!Reserve(s_count + 1)) { SetErr(WINSIZE_ERR_IO); return FALSE; }
        s_entries[s_count++] = e;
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
   先校验（与 Put 同一条判据：名字非空且不超长、比例在 ±2000% 内），再换内存、
   写一次盘；写失败就把内存回滚成原来的表 —— "表里有的 = 文件里有的"。 */
BOOL WinSizeStoreReplaceAll(const WinSizeEntry* entries, int n) {
    WinSizeStoreInit();
    if (n < 0 || (n > 0 && !entries)) { SetErr(WINSIZE_ERR_IO); return FALSE; }
    for (int i = 0; i < n; i++) {
        size_t len = wcsnlen(entries[i].name, WINSIZE_NAME_MAX);
        if (len == 0 || len >= WINSIZE_NAME_MAX) { SetErr(WINSIZE_ERR_IO); return FALSE; }
        for (int k = 0; k < 4; k++) {
            if (entries[i].ratio[k] < -WINSIZE_RATIO_LIMIT ||
                entries[i].ratio[k] >  WINSIZE_RATIO_LIMIT) {
                SetErr(WINSIZE_ERR_IO);
                return FALSE;
            }
        }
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
