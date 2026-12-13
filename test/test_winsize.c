/* test_winsize.c — 窗口大小记忆的纯模型 + 存储单测。
   照 test_copytext.c / test_plainpaste.c 的做法**直接 include 生产实现**
   （src/winsize_store.c）：这一层不含 toast / 窗口 / cap.h 全局状态，
   可以直接当一个普通 TU 编出来验。

   要钉住的几类事（都是改一行就可能悄悄坏掉的）：
     ① 一行式往返：合法行 -> 解析 -> 再格式化，字符串一字不差；
   ② 读取容错：BOM / CRLF & LF / 小写段名 / 两侧空格 / 坏行逐条跳过；
      名字在而值坏的行记成「损坏条目」并保留原文（还原时据此报警），写回照抄；
     ③ 几何：同屏同 DPI 往返误差 ≤1px；跨 DPI 按 DIP 等比换算；
     ④ 夹紧：尺寸超工作区 95% 压到 95%、DIP 很小时按 100 DIP 下限放大、
        位置越界时整窗夹回工作区；
     ⑤ 表操作：Put/Find/Delete/ReplaceAll/Count 与落盘文本的形状。 */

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

/* 直接写一份原始文件（UTF-8 字节），供"小写段名 / CRLF / BOM / 坏行"用。 */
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

/* 一条 9 字段的 entry。 */
static void FillEntry(WinSizeEntry* e) {
    memset(e, 0, sizeof(*e));
    wcscpy_s(e->name, WINSIZE_NAME_MAX, L"chrome.exe");
    e->left   = 83;                    /* 8.3% */
    e->top    = 42;                    /* 4.2% */
    e->wDip   = 1200;
    e->hDip   = 800;
    e->dpi    = 175;
    e->maximized = 1;
    wcscpy_s(e->cls, WINSIZE_CLASS_MAX, L"Chrome_WidgetWin_1");
    e->work.left = 0; e->work.top = 0; e->work.right = 2560; e->work.bottom = 1516;
    e->savedAt = 1765432100LL;
}

static BOOL EntryEqual(const WinSizeEntry* a, const WinSizeEntry* b) {
    return wcscmp(a->name, b->name) == 0
        && wcscmp(a->cls, b->cls) == 0
        && a->left == b->left && a->top == b->top
        && a->wDip == b->wDip && a->hDip == b->hDip
        && a->dpi == b->dpi && a->maximized == b->maximized
        && EqualRect(&a->work, &b->work)
        && a->savedAt == b->savedAt;
}

int main(void) {
    printf("winsize_store: 一行式往返（9 字段）\n");
    {
        WinSizeEntry e;
        memset(&e, 0, sizeof(e));
        const WCHAR* line9 =
            L"chrome.exe = 8.3,4.2,1200,800,175,1,"
            L"Chrome_WidgetWin_1,0:0:2560:1516,1765432100";
        EXPECT(ParseEntryLine(line9, &e), "解析合法行");
        EXPECT(wcscmp(e.name, L"chrome.exe") == 0 &&
               e.left == 83 && e.top == 42 &&
               e.wDip == 1200 && e.hDip == 800 &&
               e.dpi == 175 && e.maximized == 1,
               "前 6 个字段全部正确（比例 / DIP / DPI / 最大化）");
        EXPECT(wcscmp(e.cls, L"Chrome_WidgetWin_1") == 0 &&
               e.work.left == 0 && e.work.top == 0 &&
               e.work.right == 2560 && e.work.bottom == 1516 &&
               e.savedAt == 1765432100LL,
               "类名 / 工作区 / 保存时间正确");

        WCHAR line[512];
        int n = FormatEntryLine(&e, line, (int)_countof(line));
        EXPECT(n > 0 && wcscmp(line, line9) == 0,
               "再格式化与输入行一字不差");

        /* 两侧空白 / 负比例 / 空类名也能读，格式化后仍规范。 */
        WinSizeEntry neg;
        memset(&neg, 0, sizeof(neg));
        EXPECT(ParseEntryLine(L"  foo.exe   =   -1.5 , 0.0 , 640 , 480 ,"
                              L" 144 , 0 , , -10:-20:900:700 , 42  ", &neg),
               "两侧空白、负比例与空串字段可解析");
        EXPECT(neg.left == -15 && neg.top == 0 && neg.wDip == 640 &&
               neg.hDip == 480 &&
               neg.dpi == 144 && neg.maximized == 0 &&
               neg.cls[0] == 0 &&
               neg.work.left == -10 && neg.work.top == -20 &&
               neg.work.right == 900 && neg.work.bottom == 700 &&
               neg.savedAt == 42,
               "空白 / 负比例 / 空串 / 工作区解析结果正确");

        int m = FormatEntryLine(&neg, line, (int)_countof(line));
        EXPECT(m > 0 && wcscmp(line, L"foo.exe = -1.5,0.0,640,480,144,0,,"
                                     L"-10:-20:900:700,42") == 0,
               "空类名格式化后仍有逗号占位");

        /* 多于 9 个字段：只取前 9 个，多余忽略（给以后加字段留余地）。 */
        WinSizeEntry more;
        memset(&more, 0, sizeof(more));
        EXPECT(ParseEntryLine(L"many.exe = 1.0,2.0,640,480,96,0,C,"
                              L"0:0:1920:1080,123,extra,junk", &more),
               "多于 9 个字段仍可解析");
        EXPECT(more.savedAt == 123 && wcscmp(more.cls, L"C") == 0,
               "多余的字段被忽略，前 9 个不受影响");
    }

    printf("winsize_store: 文件读取的容错\n");
    {
        /* UTF-8 BOM + 小写段名 + CRLF/LF 混用 + 两侧空格 + 各类坏行 + 别的段 */
        const char* body =
            "\xEF\xBB\xBF"
            "; comment\r\n"
            "\r\n"
            "[windowsize]\r\n"
            "  chrome.exe = 8.3,4.2,1200,800,175,1,Chrome_WidgetWin_1,0:0:2560:1516,1765432100  \r\n"
            "noclass.exe = 1.0,1.0,300,200,96,0,,0:0:1:1,55\r\n"          /* 空类名 */
            "notepad.exe = 1.0,2.0,640,480,96,0,x,0:0:1920:1040\r\n"      /* 只有 8 段 */
            "bad1.exe = 1.0,2.0,abc,480,96,0,x,0:0:1:1,123\r\n"           /* 宽不是数字 */
            "bad2.exe = 3000.0,2.0,640,480,96,0,x,0:0:1:1,123\r\n"        /* 比例越界 */
            "bad3.exe = 1.0,2.0,0,480,96,0,x,0:0:1:1,123\r\n"             /* 宽为 0 */
            "bad4.exe = 1.0,2.0,640,0,96,0,x,0:0:1:1,123\r\n"             /* 高为 0 */
            "bad5.exe = 1.0,2.0,640,480,96,2,x,0:0:1:1,123\r\n"           /* 最大化非 0/1 */
            "bad6.exe = 1.0,2.0,640,480,96,0,x,0:0:2560,123\r\n"          /* 工作区缺一段 */
            "bad7.exe = 1.0,2.0,640,480,,0,x,0:0:1:1,123\r\n"             /* 空 DPI */
            "this is not a key value line\r\n"
            "extra.exe = 9.0,9.0,700,500,96,0,Extra,0:0:1:1,111,99,88\n"  /* LF + 多余字段 */
            "[other]\r\n"
            "other.exe = 5.0,5.0,800,600,96,0,x,0:0:1:1,999\r\n";         /* 别的段不读 */
        EXPECT(WinSizeStoreClearAll(), "清空，准备写原始文件");
        EXPECT(WriteRaw(body), "写一份带 BOM / 大小写段名 / 坏行 / 别的段的原始文件");
        WinSizeStoreReloadIfChanged();

        /* 8 条名字在、值坏的行 -> 损坏条目（不再当成"没存过"）；其余 3 条正常。 */
        EXPECT(WinSizeStoreCount() == 11, "3 条正常 + 8 条损坏条目，乱码行照旧跳过");
        const WinSizeEntry* c = WinSizeStoreFind(L"CHROME.EXE");
        EXPECT(c && !c->broken && c->left == 83 && c->top == 42 &&
               c->wDip == 1200 && c->hDip == 800 &&
               c->dpi == 175 && c->maximized == 1 &&
               wcscmp(c->cls, L"Chrome_WidgetWin_1") == 0 &&
               c->work.left == 0 && c->work.top == 0 &&
               c->work.right == 2560 && c->work.bottom == 1516 &&
               c->savedAt == 1765432100LL,
               "BOM + CRLF + 小写段名 + 两侧空格都能读（含快照字段）");
        const WinSizeEntry* nc = WinSizeStoreFind(L"noclass.exe");
        EXPECT(nc && nc->cls[0] == 0, "空类名按空串收下");
        const WinSizeEntry* x = WinSizeStoreFind(L"extra.exe");
        EXPECT(x && x->wDip == 700 && x->hDip == 500 && x->savedAt == 111,
               "LF 行尾与多余字段：前 9 个照常读");

        const WCHAR* brokenNames[] = { L"notepad.exe", L"bad1.exe", L"bad2.exe",
                                       L"bad3.exe", L"bad4.exe", L"bad5.exe",
                                       L"bad6.exe", L"bad7.exe" };
        int brokenOk = 0;
        for (int i = 0; i < (int)(_countof(brokenNames)); i++) {
            const WinSizeEntry* b = WinSizeStoreFind(brokenNames[i]);
            if (b && b->broken && b->raw[0]) brokenOk++;
        }
        EXPECT(brokenOk == 8, "字段不够 / 数字非法 / 工作区坏：都被记成损坏条目并保留原文");
        const WinSizeEntry* raw = WinSizeStoreFind(L"bad1.exe");
        EXPECT(raw && wcscmp(raw->raw, L"bad1.exe = 1.0,2.0,abc,480,96,0,x,0:0:1:1,123") == 0,
               "损坏条目的原文去掉两侧空白后原样保留");
        EXPECT(WinSizeStoreFind(L"other.exe") == NULL, "[WindowSize] 之外的段不读");

        /* 写回：损坏行原样照抄；用正常数据覆盖同名条目后损坏标记消失 */
        WinSizeEntry ok;
        memset(&ok, 0, sizeof(ok));
        wcscpy_s(ok.name, WINSIZE_NAME_MAX, L"new.exe");
        ok.left = 10; ok.top = 20; ok.wDip = 300; ok.hDip = 200; ok.savedAt = 42;
        EXPECT(WinSizeStorePut(&ok), "Put 一条正常记录（触发整表写回）");
        char text2[16384];
        EXPECT(ReadRaw(text2, (int)sizeof(text2)) &&
               strstr(text2, "bad1.exe = 1.0,2.0,abc,480,96,0,x,0:0:1:1,123") != NULL,
               "写回时损坏行原样照抄");
        WinSizeEntry fix = ok;
        wcscpy_s(fix.name, WINSIZE_NAME_MAX, L"bad1.exe");
        fix.wDip = 640; fix.hDip = 480;
        EXPECT(WinSizeStorePut(&fix), "Put 覆盖损坏条目");
        const WinSizeEntry* fx = WinSizeStoreFind(L"bad1.exe");
        EXPECT(fx && !fx->broken && fx->wDip == 640 && fx->hDip == 480,
               "覆盖后损坏标记消失、值已更新");
        EXPECT(WinSizeStoreFind(L"other.exe") == NULL, "[WindowSize] 之外的段不读");
    }
printf("winsize_store: 几何往返 / 跨 DPI\n");
    {
        RECT work = { 0, 0, 1920, 1080 };
        RECT vis  = { 100, 50, 1300, 850 };
        WinSizeEntry e;
        memset(&e, 0, sizeof(e));
        WinSizeFromRect(&vis, &work, 96, &e.left, &e.top, &e.wDip, &e.hDip);
        EXPECT(e.left == 52 && e.top == 46, "位置千分比正确（左 52 / 上 46）");
        EXPECT(e.wDip == 1200 && e.hDip == 800, "96 DPI 下 DIP = 像素（1200 × 800）");

        RECT back;
        EXPECT(WinSizeToRect(&e, &work, 96, &back), "WinSizeToRect 成功");
        EXPECT(AbsI((int)(back.left - vis.left)) <= 1 &&
               AbsI((int)(back.top - vis.top)) <= 1 &&
               AbsI((int)(back.right - vis.right)) <= 1 &&
               AbsI((int)(back.bottom - vis.bottom)) <= 1,
               "同屏同 DPI 往返误差 ≤1px");

        /* 跨 DPI：同一个 1200×800 DIP，在 192 DPI 上应是 2400×1600 像素。 */
        RECT work2 = { 0, 0, 3840, 2160 };
        RECT hi;
        EXPECT(WinSizeToRect(&e, &work2, 192, &hi), "192 DPI 下 WinSizeToRect 成功");
        EXPECT(AbsI((int)(hi.right - hi.left) - 2400) <= 1 &&
               AbsI((int)(hi.bottom - hi.top) - 1600) <= 1,
               "跨 DPI：1200×800 DIP -> 2400×1600 px（±1px）");

        /* 反向：192 DPI 下 2400×1600 像素 -> 1200×800 DIP。 */
        int l, t, wd, hd;
        WinSizeFromRect(&hi, &work2, 192, &l, &t, &wd, &hd);
        EXPECT(wd == 1200 && hd == 800, "FromRect 反向：192 DPI 像素 -> DIP 正确");
    }

    printf("winsize_store: 尺寸 / 位置夹紧\n");
    {
        RECT work = { 0, 0, 1920, 1080 };
        WinSizeEntry e;
        memset(&e, 0, sizeof(e));

        e.wDip = 2000; e.hDip = 2000;          /* 超过工作区 95% */
        RECT r;
        EXPECT(WinSizeToRect(&e, &work, 96, &r), "超大尺寸仍返回可用矩形");
        EXPECT(r.right - r.left == 1920 * 95 / 100 &&
               r.bottom - r.top == 1080 * 95 / 100,
               "尺寸超工作区 95% 时被压到 95%");

        e.wDip = 30; e.hDip = 30;              /* 绝对下限 100 DIP */
        EXPECT(WinSizeToRect(&e, &work, 96, &r), "极小 DIP 仍返回可用矩形");
        EXPECT(r.right - r.left == 100 && r.bottom - r.top == 100,
               "DIP 30 时按 100 DIP 下限放大（不按工作区百分比撑大）");

        e.wDip = 1200; e.hDip = 800;
        e.left = 5000; e.top = 5000;           /* 500%：越界 */
        EXPECT(WinSizeToRect(&e, &work, 96, &r), "越界位置仍返回可用矩形");
        EXPECT(r.left == work.right - 1200 && r.top == work.bottom - 800 &&
               r.right <= work.right && r.bottom <= work.bottom,
               "位置越界时整窗夹回工作区");

        RECT badWork = { 0, 0, 0, 0 };
        EXPECT(!WinSizeToRect(&e, &badWork, 96, &r), "工作区尺寸为 0 -> 返回 FALSE");

        e.wDip = 0;
        EXPECT(!WinSizeToRect(&e, &work, 96, &r), "宽 DIP <= 0 -> 返回 FALSE");
    }

    printf("winsize_store: 表增删改与落盘形状\n");
    {
        const WCHAR* path = WinSizeStorePath();
        EXPECT(path && wcsstr(path, L"WindowSizes.ini") != NULL,
               "存储路径 = exe 同目录的 WindowSizes.ini");

        EXPECT(WinSizeStoreClearAll(), "先清空");
        EXPECT(WinSizeStoreCount() == 0, "清空后条数为 0");

        WinSizeEntry a;
        FillEntry(&a);
        EXPECT(WinSizeStoreReplaceAll(&a, 1), "ReplaceAll 写入一条（保留 savedAt）");

        char text[8192];
        EXPECT(ReadRaw(text, (int)sizeof(text)) &&
               strstr(text, "[WindowSize]") != NULL,
               "落盘文本含 [WindowSize] 段");
        EXPECT(strstr(text, "chrome.exe = 8.3,4.2,1200,800,175,1,"
                            "Chrome_WidgetWin_1,0:0:2560:1516,1765432100") != NULL,
               "落盘是一行 9 字段：比例 / DIP / DPI / 最大化 / 类名 / 工作区 / 时间");
        EXPECT(strstr(text, "WidthDip") == NULL &&
               strstr(text, "WidthPx") == NULL &&
               strstr(text, "Class=") == NULL &&
               strstr(text, "Monitor=") == NULL &&
               strstr(text, "Title=") == NULL,
               "旧的 Key=Value 写法不再出现");

        /* 清空（文件变小）后再写回同样的正文，强制走一次真正的"读盘解析"。 */
        EXPECT(WinSizeStoreClearAll(), "清空，制造一次真实的重新读取");
        EXPECT(WriteRaw(text), "把落盘正文原样写回");
        WinSizeStoreReloadIfChanged();

        const WinSizeEntry* got = WinSizeStoreFind(L"CHROME.EXE");
        EXPECT(got != NULL, "读回后大小写不敏感地找到 chrome.exe");
        EXPECT(got && EntryEqual(&a, got), "读回的所有字段一致");

        WinSizeEntry b = a;
        b.wDip = 640; b.hDip = 480;
        EXPECT(WinSizeStorePut(&b), "同名 Put（覆盖），savedAt 由 Put 刷新");
        EXPECT(WinSizeStoreCount() == 1, "覆盖不增加条数");
        got = WinSizeStoreFind(L"chrome.exe");
        EXPECT(got && got->wDip == 640 && got->hDip == 480 && got->savedAt > 0,
               "覆盖后尺寸已更新、保存时间已刷新");
        EXPECT(ReadRaw(text, (int)sizeof(text)) &&
               strstr(text, "chrome.exe = 8.3,4.2,640,480,175,1,") != NULL,
               "覆盖后落盘仍是一行 9 字段");

        WinSizeEntry c = a;
        wcscpy_s(c.name, WINSIZE_NAME_MAX, L"notepad.exe");
        EXPECT(WinSizeStorePut(&c), "Put notepad.exe");
        EXPECT(WinSizeStoreCount() == 2, "Count = 2");

        EXPECT(WinSizeStoreDeleteAt(0), "DeleteAt(0)");
        EXPECT(WinSizeStoreCount() == 1 && WinSizeStoreFind(L"chrome.exe") == NULL,
               "删除后 chrome 不在表里");
        EXPECT(WinSizeStoreFind(L"notepad.exe") != NULL, "另一条仍在");

        WinSizeEntry bad = a;
        bad.wDip = 0;
        EXPECT(!WinSizeStoreReplaceAll(&bad, 1), "宽 DIP <= 0 的条目被拒绝");

        EXPECT(WinSizeStoreClearAll(), "ClearAll");
        EXPECT(WinSizeStoreCount() == 0, "清空后条数回到 0");
        EXPECT(ReadRaw(text, (int)sizeof(text)) &&
               strstr(text, "[WindowSize]") != NULL &&
               strstr(text, "chrome.exe") == NULL &&
               strstr(text, "notepad.exe") == NULL,
               "清空后文件里没有条目、段头仍在");
    }

    EXPECT(WinSizeStoreClearAll(), "收尾清空");


    printf("winsize_store: 只改尺寸（保持当前位置）\n");
    {
        RECT work = { 0, 0, 1920, 1080 };

        /* ① 当前位置完全在工作区内、目标尺寸也放得下：位置一格都不动 */
        RECT want = { 0, 0, 800, 600 };
        RECT cur  = { 300, 200, 1100, 800 };
        WinSizeKeepPosition(&want, &cur, &work);
        EXPECT(want.left == 300 && want.top == 200 &&
               want.right == 1100 && want.bottom == 800,
               "位置不变：目标取当前左上角，尺寸保持不变");

        /* ② 靠右下角、尺寸变大后溢出：只挪必要的量，右/下边贴上工作区边缘 */
        RECT want2 = { 0, 0, 900, 700 };
        RECT cur2  = { 1500, 900, 2400, 1600 };
        WinSizeKeepPosition(&want2, &cur2, &work);
        EXPECT(want2.right == work.right && want2.bottom == work.bottom,
               "溢出时右/下边贴住工作区边缘");
        EXPECT(want2.left == 1020 && want2.top == 380,
               "只挪必要的量（不是重新居中：左 1020 / 上 380）");

        /* ③ 当前左上角在工作区外（比如换了更小的屏）：拉回工作区左上角 */
        RECT want3 = { 0, 0, 400, 300 };
        RECT cur3  = { -500, -400, 100, 100 };
        WinSizeKeepPosition(&want3, &cur3, &work);
        EXPECT(want3.left == work.left && want3.top == work.top,
               "当前在屏幕外时回到工作区左上角");
        EXPECT(want3.right - want3.left == 400 && want3.bottom - want3.top == 300,
               "尺寸仍然不变");
    }

    TfFailList();
    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "PASSED",
           fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}