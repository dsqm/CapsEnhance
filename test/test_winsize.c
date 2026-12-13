/* test_winsize.c — 窗口大小记忆的纯模型 + 存储单测。
   照 test_copytext.c / test_plainpaste.c 的做法**直接 include 生产实现**
   （src/winsize_store.c）：这一层不含 toast / 窗口 / cap.h 全局状态，
   可以直接当一个普通 TU 编出来验。

   要钉住的四类事（都是改一行就可能悄悄坏掉的）：
     ① 比例往返：同一工作区 rect -> ratio -> rect 必须完全一致；
     ② 跨分辨率：1920×1080 存的比例，换到 2560×1440 后每条边距误差 ≤1px；
     ③ 夹紧：越界比例经 WinSizeClampIntoWork 后必须整窗落在工作区内；
     ④ 行解析/格式化与表操作：合法行往返、坏行逐行跳过、增删改查与
        落盘文本的形状。 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "winsize_store.h"
#include "winsize_store.c"   /* 纯模型：直接包含生产实现，不经链接 */

#include "test_fails.h"      /* 失败项清单：汇总时再列一遍，省得往上翻 */

static int fails = 0;

#define EXPECT(cond, name) do {                                      \
    if (cond) printf("  [OK]   %s\n", name);                         \
    else { printf("  [FAIL] %s\n", name); TfAddFail(name); fails++; } \
} while (0)

static int AbsI(int v) { return v < 0 ? -v : v; }

/* 直接写一份原始文件（UTF-8 字节），供"大小写段名 / CRLF / 坏行"用。 */
static BOOL WriteRaw(const char* bytes) {
    HANDLE f = CreateFileW(WinSizeStorePath(), GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    DWORD len = (DWORD)strlen(bytes);
    DWORD wrote = 0;
    BOOL ok = WriteFile(f, bytes, len, &wrote, NULL) && wrote == len;
    CloseHandle(f);
    return ok;
}

/* 读回文件（跳过 BOM），用来断言落盘文本的形状。 */
static BOOL ReadRaw(char* out, int cap) {
    out[0] = 0;
    HANDLE f = CreateFileW(WinSizeStorePath(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    DWORD got = 0;
    BOOL ok = ReadFile(f, out, (DWORD)(cap - 1), &got, NULL);
    CloseHandle(f);
    if (!ok) return FALSE;
    out[got] = 0;
    if (got >= 3 && (unsigned char)out[0] == 0xEF &&
        (unsigned char)out[1] == 0xBB && (unsigned char)out[2] == 0xBF)
        memmove(out, out + 3, got - 2);   /* 连结尾 0 一起挪 */
    return TRUE;
}

int main(void) {
    printf("winsize_store: 比例往返\n");
    {
        RECT work = { 0, 0, 1920, 1080 };
        RECT vis  = { 100, 50, 1300, 850 };
        int ratio[4];
        WinSizeRatioFromRect(&vis, &work, ratio);
        RECT back;
        WinSizeRectFromRatio(ratio, &work, &back);
        EXPECT(EqualRect(&vis, &back) != FALSE,
               "同一工作区 rect -> ratio -> rect 完全一致");
        EXPECT(ratio[0] == 52 && ratio[1] == 46 && ratio[2] == 323 && ratio[3] == 213,
               "千分比数值正确（左 52 / 上 46 / 右 323 / 下 213）");
    }

    printf("winsize_store: 跨分辨率\n");
    {
        RECT work1 = { 0, 0, 1920, 1080 };
        RECT vis1  = { 100, 50, 1300, 850 };
        int ratio[4];
        WinSizeRatioFromRect(&vis1, &work1, ratio);

        RECT work2 = { 0, 0, 2560, 1440 };
        RECT vis2;
        WinSizeRectFromRatio(ratio, &work2, &vis2);

        /* 期望边距 = 原边距按工作区尺寸等比缩放（整数除法即可，误差只可能
           来自 1px 的取整）。 */
        int l = (int)(vis2.left   - work2.left);
        int t = (int)(vis2.top    - work2.top);
        int r = (int)(work2.right - vis2.right);
        int b = (int)(work2.bottom- vis2.bottom);
        int el = 100 * 2560 / 1920;
        int et =  50 * 1440 / 1080;
        int er = 620 * 2560 / 1920;
        int eb = 230 * 1440 / 1080;
        EXPECT(AbsI(l - el) <= 1, "换到 2560×1440：左边距误差 ≤1px");
        EXPECT(AbsI(t - et) <= 1, "换到 2560×1440：上边距误差 ≤1px");
        EXPECT(AbsI(r - er) <= 1, "换到 2560×1440：右边距误差 ≤1px");
        EXPECT(AbsI(b - eb) <= 1, "换到 2560×1440：下边距误差 ≤1px");
    }

    printf("winsize_store: 夹紧\n");
    {
        RECT work = { 0, 0, 1920, 1080 };
        int bad[4] = { -5000, -5000, 5000, 5000 };   /* 左右都越界 */
        RECT r;
        WinSizeRectFromRatio(bad, &work, &r);
        WinSizeClampIntoWork(&r, &work);
        EXPECT(r.left >= work.left && r.top >= work.top &&
               r.right <= work.right && r.bottom <= work.bottom &&
               r.right >= r.left && r.bottom >= r.top,
               "越界比例夹紧后整窗落在工作区内");

        int huge[4] = { 20000, 20000, 20000, 20000 };
        WinSizeRectFromRatio(huge, &work, &r);
        WinSizeClampIntoWork(&r, &work);
        EXPECT(r.left >= work.left && r.top >= work.top &&
               r.right <= work.right && r.bottom <= work.bottom &&
               r.right >= r.left && r.bottom >= r.top,
               "极端比例（±2000%）也不会把矩形甩到工作区外");
    }

    printf("winsize_store: 行解析 / 格式化\n");
    {
        WinSizeEntry e;
        memset(&e, 0, sizeof(e));
        wcscpy_s(e.name, WINSIZE_NAME_MAX, L"chrome.exe");
        e.ratio[0] = 83; e.ratio[1] = 42; e.ratio[2] = 83; e.ratio[3] = 111;
        e.savedAt = 1765432100LL;

        WCHAR line[256];
        int n = WinSizeFormatLine(e.name, e.ratio, e.savedAt, line, 256);
        EXPECT(n > 0 && wcscmp(line, L"chrome.exe = 8.3,4.2,8.3,11.1,1765432100") == 0,
               "格式化 = 名字 = 百分比(一位小数)…,Unix 秒");

        WinSizeEntry got;
        EXPECT(WinSizeParseLine(line, &got) &&
               wcscmp(got.name, L"chrome.exe") == 0 &&
               got.ratio[0] == 83 && got.ratio[1] == 42 &&
               got.ratio[2] == 83 && got.ratio[3] == 111 &&
               got.savedAt == 1765432100LL,
               "合法行往返一致");

        EXPECT(WinSizeParseLine(L"  chrome.exe  =  8.3 , 4.2 ,8.3, 11.1 , 1765432100 ",
                                &got) &&
               wcscmp(got.name, L"chrome.exe") == 0 && got.ratio[1] == 42,
               "等号/逗号两侧的空格都能容忍");

        EXPECT(!WinSizeParseLine(L"chrome.exe = 8.3,4.2,8.3", &got),
               "缺字段的坏行被跳过");
        EXPECT(!WinSizeParseLine(L"chrome.exe = abc,4.2,8.3,11.1,1", &got),
               "非数字字段被跳过");
        EXPECT(!WinSizeParseLine(L"chrome.exe = 8.3,4.2,8.3,11.1", &got),
               "缺少保存时间的行被跳过");
        EXPECT(!WinSizeParseLine(L"big.exe = 2000.1,1.0,1.0,1.0,1", &got),
               "比例超出 ±2000% 的行被跳过");
        EXPECT(!WinSizeParseLine(L"; 注释", &got) &&
               !WinSizeParseLine(L"", &got) &&
               !WinSizeParseLine(L"[WindowSize]", &got),
               "注释 / 空行 / 段头都不是数据行");
    }

    printf("winsize_store: 表增删改（真实读写 WindowSizes.ini）\n");
    {
        const WCHAR* path = WinSizeStorePath();
        EXPECT(path && wcsstr(path, L"WindowSizes.ini") != NULL,
               "存储路径 = exe 同目录的 WindowSizes.ini");

        EXPECT(WinSizeStoreClearAll(), "先清空");
        EXPECT(WinSizeStoreCount() == 0, "清空后条数为 0");

        int a[4] = { 83, 42, 83, 111 };
        EXPECT(WinSizeStorePut(L"chrome.exe", a), "Put chrome.exe");
        EXPECT(WinSizeStoreCount() == 1, "Count = 1");
        const WinSizeEntry* e = WinSizeStoreFind(L"CHROME.EXE");
        EXPECT(e && e->ratio[0] == 83 && e->savedAt > 0,
               "Find 大小写不敏感，savedAt 已填 Unix 秒");

        int b[4] = { 10, 20, 30, 40 };
        EXPECT(WinSizeStorePut(L"chrome.exe", b), "同名再 Put（覆盖）");
        EXPECT(WinSizeStoreCount() == 1, "覆盖不增加条数");
        e = WinSizeStoreFind(L"chrome.exe");
        EXPECT(e && e->ratio[0] == 10 && e->ratio[3] == 40, "覆盖后比例已更新");

        char text[4096];
        EXPECT(ReadRaw(text, (int)sizeof(text)) &&
               strstr(text, "[WindowSize]") != NULL &&
               strstr(text, "chrome.exe = 1.0,2.0,3.0,4.0,") != NULL,
               "落盘文本：段名 + 一位小数的百分比 + Unix 秒");

        int c[4] = { 1, 2, 3, 4 };
        EXPECT(WinSizeStorePut(L"notepad.exe", c), "Put notepad.exe");
        EXPECT(WinSizeStoreCount() == 2, "Count = 2");

        EXPECT(WinSizeStoreDeleteAt(0), "DeleteAt(0)");
        EXPECT(WinSizeStoreCount() == 1 && WinSizeStoreFind(L"chrome.exe") == NULL,
               "删除后 chrome 不在表里");
        EXPECT(WinSizeStoreFind(L"notepad.exe") != NULL, "另一条仍在");

        EXPECT(WinSizeStoreClearAll(), "ClearAll");
        EXPECT(WinSizeStoreCount() == 0, "清空后条数回到 0");
        EXPECT(ReadRaw(text, (int)sizeof(text)) &&
               strstr(text, "[WindowSize]") != NULL &&
               strstr(text, "chrome.exe") == NULL,
               "清空后文件只剩段头/注释");
    }

    printf("winsize_store: 文件读取的容错\n");
    {
        /* 小写段名 + CRLF + 空行 + 注释 + 三条坏行 + 另一个段 */
        const char* body =
            "; comment\r\n"
            "\r\n"
            "[windowsize]\r\n"
            "  Chrome.EXE  = 8.3 , 4.2 , 8.3 , 11.1 , 1765432100\r\n"
            "this is not a data line\r\n"
            "broken = 1,2,3\r\n"
            "big = 3000.0,1.0,1.0,1.0,1\r\n"
            "[Other]\r\n"
            "foo.exe = 1.0,1.0,1.0,1.0,1\r\n";
        EXPECT(WriteRaw(body), "写一份带坏行/小写段名的原始文件");
        WinSizeStoreReloadIfChanged();

        EXPECT(WinSizeStoreCount() == 1, "只留下 1 条合法数据（坏行逐行跳过）");
        const WinSizeEntry* e = WinSizeStoreFind(L"chrome.exe");
        EXPECT(e && e->ratio[0] == 83 && e->ratio[3] == 111,
               "小写段名 + 空格 + CRLF 都能读");
        EXPECT(WinSizeStoreFind(L"foo.exe") == NULL,
               "别的段里的行不会被读进来");
    }

    printf("winsize_store: 文件变了就重读\n");
    {
        const char* body =
            "[WindowSize]\r\n"
            "notepad.exe = 1.0,2.0,3.0,4.0,123\r\n";
        EXPECT(WriteRaw(body), "外部改文件（模拟设置页保存）");
        WinSizeStoreReloadIfChanged();
        EXPECT(WinSizeStoreCount() == 1 &&
               WinSizeStoreFind(L"notepad.exe") != NULL &&
               WinSizeStoreFind(L"chrome.exe") == NULL,
               "文件大小变了 -> 自动重读，旧条目消失");
    }

    printf("winsize_store: ReplaceAll 整体替换\n");
    {
        WinSizeEntry v[2];
        memset(v, 0, sizeof(v));
        wcscpy_s(v[0].name, WINSIZE_NAME_MAX, L"alpha.exe");
        v[0].ratio[0] = 10; v[0].ratio[1] = 20;
        v[0].ratio[2] = 30; v[0].ratio[3] = 40;
        v[0].savedAt = 111;
        wcscpy_s(v[1].name, WINSIZE_NAME_MAX, L"beta.exe");
        v[1].ratio[0] = 50; v[1].ratio[1] = 60;
        v[1].ratio[2] = 70; v[1].ratio[3] = 80;
        v[1].savedAt = 222;

        EXPECT(WinSizeStoreReplaceAll(v, 2), "ReplaceAll 写入两条");
        EXPECT(WinSizeStoreCount() == 2, "替换后 Count = 2");
        const WinSizeEntry* a = WinSizeStoreFind(L"ALPHA.EXE");
        const WinSizeEntry* b = WinSizeStoreFind(L"beta.exe");
        EXPECT(a && a->ratio[3] == 40 && a->savedAt == 111, "第一条内容正确");
        EXPECT(b && b->ratio[0] == 50 && b->savedAt == 222, "第二条内容正确");

        char text[4096];
        EXPECT(ReadRaw(text, (int)sizeof(text)) &&
               strstr(text, "alpha.exe = 1.0,2.0,3.0,4.0,111") != NULL &&
               strstr(text, "beta.exe = 5.0,6.0,7.0,8.0,222") != NULL,
               "文件里两条都在（一次写盘）");

        EXPECT(WinSizeStoreReplaceAll(NULL, 0), "ReplaceAll(n=0) 等价于清空");
        EXPECT(WinSizeStoreCount() == 0 && WinSizeStoreFind(L"alpha.exe") == NULL,
               "清空后 Count = 0、Find 为空");
        EXPECT(ReadRaw(text, (int)sizeof(text)) &&
               strstr(text, "[WindowSize]") != NULL &&
               strstr(text, "alpha.exe") == NULL,
               "清空后文件只剩段头/注释");
    }

    EXPECT(WinSizeStoreClearAll(), "收尾清空");

    TfFailList();
    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "PASSED",
           fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
