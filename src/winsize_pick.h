/* ================= 窗口大小记忆：抓取一个窗口的当前比例（共享） =================
   主程序的 `Caps+Alt+D` 与设置页的「从当前窗口重新抓取」要的是**同一件事**：
   光标下是哪个顶层窗口、它的进程 exe 名、视觉矩形、所在显示器的工作区、以及
   由此算出的四条边距千分比。这段逻辑原先只在 winsize.c 里、且是 static，
   设置页要复用就只能抄第二份 —— 于是拆到这里。

   依赖刻意压到最小：Win32 + winsize_store.h（比例换算的唯一实现）。
   不碰 toast / cap.h 的全局状态，所以 settings.exe 能直接链接它；
   `winsize.c` 与设置页都调这里，两边的"什么算可用窗口"永远一致。

   注意 `WinSizePickTarget` 排除的是**调用进程自己**（GetCurrentProcessId）：
   主程序里排除托盘/提示浮层，设置页里排除设置窗口本身。 */
#ifndef WINSIZE_PICK_H
#define WINSIZE_PICK_H

#include <windows.h>

/* 光标下的可用顶层窗口。排除：本进程 / 壳窗口（桌面、任务栏）/
   不可见 / 最小化。不可用时返回 FALSE 并置 *out = NULL（调用方提示
   「没找到窗口」，不回退前台窗口）。 */
BOOL WinSizePickTarget(POINT pt, HWND* out);

/* 目标窗口所属进程的 exe 名（如 chrome.exe）。拿不到返回 FALSE。 */
BOOL WinSizePickExe(HWND h, WCHAR* out, int cap);

/* 一次拿全：视觉矩形（DWM 扩展边框，失败回退窗口矩形）+ 工作区 + 比例。
   ratio 可为 NULL（只要矩形/工作区）。任一必需项查询失败返回 FALSE。 */
BOOL WinSizePickCapture(HWND h, int ratio[4], RECT* visual, RECT* work);

#endif /* WINSIZE_PICK_H */
