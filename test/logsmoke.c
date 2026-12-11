/* logsmoke.c - 冒烟验证 CapLog 的日志落盘（log_path 宽字符路径 + _wfopen，
 * 以及"一次记录一个 log\ 子目录里的时间戳文件"这条新规矩）。
 * 启动 CapsEnhance.exe -> 投递 WM_PROBE（等价 C+` 开始记录）-> 确认新建的
 * 会话日志里出现 "REC START" -> 把它撑到超上限 -> 再投递 WM_PROBE（结束
 * 记录，仍写同一文件）应自动轮转 -> 结束进程、清掉冒烟产物。 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>

/* 测试 exe 住在 obj\test\，主程序与其 log\ 都在 <仓库根>\bin\ 下。
   从自身目录向上找 bin\CapsEnhance.exe，找到的目录记进 g_root。 */
static WCHAR g_root[MAX_PATH];

static const WCHAR* logpattern(const WCHAR* pat) {
    static WCHAR buf[MAX_PATH];
    _snwprintf_s(buf, MAX_PATH, _TRUNCATE, L"%s\\log\\%s", g_root, pat);
    return buf;
}

static BOOL FindMainExe(WCHAR* exe, DWORD cap) {
    WCHAR dir[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, dir, MAX_PATH);
    if (!n || n >= MAX_PATH) return FALSE;
    for (int up = 0; up < 5; up++) {
        WCHAR* slash = NULL;
        for (DWORD i = (DWORD)wcslen(dir) - 1; i > 0; i--)
            if (dir[i] == L'\\') { slash = &dir[i]; break; }
        if (!slash) return FALSE;
        *slash = 0;
        _snwprintf_s(exe, cap, _TRUNCATE, L"%s\\bin\\CapsEnhance.exe", dir);
        if (GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES) {
            _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%s\\bin", dir);
            return TRUE;
        }
    }
    return FALSE;
}

/* 文件字节数（失败返回 -1） */
static long long file_size(const WCHAR* p) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(p, GetFileExInfoStandard, &d)) return -1;
    return ((long long)d.nFileSizeHigh << 32) | (long long)d.nFileSizeLow;
}

/* 会话日志名：CapsEnhance-<YYYYMMDD>-<HHMMSS>[-<序号>].log。
   按形状逐段判，不用 `CapsEnhance-*.log` 一把梭：同目录下还按日放着背景日志
   （CapsEnhanceBackground-<YYYYMMDD>.log），宽松匹配会把那份当成"最新会话"，
   然后拿它去验轮转 —— 一份本来就没超限的文件自然验不过。 */
static BOOL is_session_name(const WCHAR* name) {
    static const WCHAR* pfx = L"CapsEnhance-";
    size_t n = wcslen(pfx);
    if (wcsncmp(name, pfx, n) != 0) return FALSE;
    const WCHAR* p = name + n;
    for (int i = 0; i < 8; i++, p++) if (*p < L'0' || *p > L'9') return FALSE;
    if (*p != L'-') return FALSE;
    p++;
    for (int i = 0; i < 6; i++, p++) if (*p < L'0' || *p > L'9') return FALSE;
    if (*p == L'-') {                    /* 同一秒里的第二份：-<序号> */
        p++;
        if (*p < L'0' || *p > L'9') return FALSE;
        while (*p >= L'0' && *p <= L'9') p++;
    }
    return wcscmp(p, L".log") == 0;
}

/* 删掉本次冒烟**自己产生的**会话日志（写入时间晚于 startedFt 的那些）。
   不要写成"删光 log\ 下所有 CapsEnhance*.log"：那里面还有用户自己的记录
   ——跑一次 CI 就把人家的历史诊断记录清空，实测踩过（本次开发中就删掉过
   一份用户刚录的会话日志）。
   按日命名的那份背景日志（CapsEnhanceBackground-<YYYYMMDD>.log）**一概不碰**：
   它可能同时装着用户今天早些时候的真实告警，就算本次冒烟往里补了一行，
   删整份也是删掉了别人的证据。 */
static void clear_new_logs(const FILETIME* startedFt) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(logpattern(L"CapsEnhance*.log"), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!is_session_name(fd.cFileName)) continue;
        if (CompareFileTime(&fd.ftLastWriteTime, startedFt) <= 0) continue;
        WCHAR p[MAX_PATH];
        _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%s\\log\\%s", g_root, fd.cFileName);
        DeleteFileW(p);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

/* 找到本次记录新建的会话日志；有多份时取最后写的那份。
   `after` 之后的才算（= 本次冒烟产生的）：只按"最新"挑，会在"记录其实没开成"
   时把用户上一次的记录当成本次的 —— 接着往那份文件里灌 3MB、再当成自己的删掉。
   实测踩过：一次失败把用户前一天的会话日志删了。 */
static int find_session(WCHAR* out, size_t cap, const FILETIME* after) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(logpattern(L"CapsEnhance-*.log"), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    BOOL hit = FALSE;
    FILETIME best;
    memset(&best, 0, sizeof(best));
    do {
        if (!is_session_name(fd.cFileName)) continue;
        if (after && CompareFileTime(&fd.ftLastWriteTime, after) < 0) continue;
        if (hit && CompareFileTime(&fd.ftLastWriteTime, &best) <= 0) continue;
        best = fd.ftLastWriteTime;
        _snwprintf_s(out, cap, _TRUNCATE, L"%s\\log\\%s", g_root, fd.cFileName);
        hit = TRUE;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return hit ? 1 : 0;
}

int main(void) {
    WCHAR exe[MAX_PATH];
    if (!FindMainExe(exe, MAX_PATH)) {
        printf("cannot locate bin\\CapsEnhance.exe upward from my own dir\n");
        return 2;
    }

    /* 本次冒烟的时间起点：结束时只删比它新的日志（= 本次产生的），
       用户自己的记录一律不动。 */
    FILETIME startedFt;
    GetSystemTimeAsFileTime(&startedFt);

    STARTUPINFOW si; PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(exe, exe, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        wprintf(L"cannot start CapsEnhance.exe (path='%s') GetLastError=%lu\n",
                exe, GetLastError());
        return 2;
    }
    DWORD pid = pi.dwProcessId;      /* 只在下面那条失败信息里用得上 */
    CloseHandle(pi.hThread);

    HWND h = NULL;
    for (int i = 0; i < 30 && !h; i++) {
        h = FindWindowW(L"CapsEnhanceMain", NULL);
        if (!h) Sleep(100);
    }
    if (!h) {
        printf("no window (pid=%lu)\n", (unsigned long)pid);
        TerminateProcess(pi.hProcess, 2); CloseHandle(pi.hProcess);
        return 2;
    }
    Sleep(300);

    /* WM_PROBE = WM_APP+6：第一次投递 = C+` 开始记录，应新建一份带时间戳的会话日志 */
    PostMessageW(h, WM_APP + 6, 0, 0);
    Sleep(800);

    int ok = 1;
    WCHAR sess[MAX_PATH];
    if (find_session(sess, MAX_PATH, &startedFt)) {
        printf("[OK]   开始记录新建了会话日志 %ls\n", sess);
    } else {
        printf("[FAIL] log\\ 里没有时间戳会话日志（记录没开成新文件）\n");
        TerminateProcess(pi.hProcess, 0); CloseHandle(pi.hProcess);
        return 1;
    }

    FILE* f = NULL;
    int started = 0;
    if (_wfopen_s(&f, sess, L"r") == 0 && f) {
        char line[512];
        while (fgets(line, sizeof(line), f)) {
            if (strstr(line, "REC START")) { started = 1; break; }
        }
        fclose(f);
    }
    printf(started ? "[OK]   log written via wide path (_wfopen)\n"
                   : "[FAIL] log not written\n");
    if (!started) ok = 0;

    /* 轮转：把本次会话日志撑到超过 LogMaxKB（默认 2048），写真实文本行
       （约 3MB），而不是 NUL 填充——更接近实际日志 */
    FILE* big = NULL;
    if (_wfopen_s(&big, sess, L"a") == 0 && big) {
        for (int i = 0; i < 42000; i++)
            fprintf(big, "%08d padding line to grow the log file, xxxxxxxxxxxxxxxxxxxxxxxx\n", i);
        fputs("LOGROTATE-TAIL-MARKER last line of the old log\n", big);
        fclose(big);
    }
    long long before = file_size(sess);

    /* 第二次投递 = 结束记录：REC END 仍写同一个文件，这次写入应触发轮转 */
    PostMessageW(h, WM_APP + 6, 0, 0);
    Sleep(800);

    /* 轮转：超过 LogMaxKB 后应保留最近的一半，并留下标记行 */
    long long after = file_size(sess);
    int rotated = 0, keptTail = 0;
    FILE* f2 = NULL;
    if (_wfopen_s(&f2, sess, L"r") == 0 && f2) {
        char line[512];
        while (fgets(line, sizeof(line), f2)) {
            if (strstr(line, "日志已达上限")) rotated = 1;
            if (strstr(line, "LOGROTATE-TAIL-MARKER")) keptTail = 1;
        }
        fclose(f2);
    }
    int sizeOK = (before > 2 * 1024 * 1024) && (after > 0) && (after <= 2048LL * 1024);
    printf(sizeOK ? "[OK]   log rotated: %lld KB -> %lld KB (<= LogMaxKB)\n"
                  : "[FAIL] log size not trimmed (before=%lld after=%lld)\n",
           before / 1024, after / 1024, before, after);
    printf(rotated ? "[OK]   rotation marker written\n"
                   : "[FAIL] rotation marker missing\n");
    printf(keptTail ? "[OK]   recent content kept\n"
                    : "[FAIL] recent content lost\n");
    if (!sizeOK || !rotated || !keptTail) ok = 0;

    /* NavProbe 会弹 MessageBox 阻塞主线程，直接结束进程即可 */
    TerminateProcess(pi.hProcess, 0);
    CloseHandle(pi.hProcess);
    clear_new_logs(&startedFt);     /* 只清本次冒烟产生的日志 */
    return ok ? 0 : 1;
}
