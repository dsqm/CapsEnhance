/* ================= 窗口大小记忆：抓取一个窗口的当前状态（共享） =================
   主程序的 `Caps+Alt+D` 与设置页的「从当前窗口重新抓取」要的是**同一件事**：
   光标下是哪个顶层窗口、它的 exe 名、视觉矩形、所在显示器的工作区 / DPI，
   以及由此算出的 DIP 尺寸与位置千分比。

   这段逻辑原先只在 winsize.c 里、且是 static，设置页要复用就只能抄第二份 ——
   于是拆到这里。最大化 / 最小化"按还原态尺寸"的处理也在这里（不是 winsize.c
   的业务），设置页抓到的尺寸与主程序保存的尺寸因此永远同一口径。

   依赖刻意压到最小：Win32 + winsize_store.h（DIP / 比例换算的唯一实现）。
   不碰 toast / cap.h 的全局状态，所以 settings.exe 能直接链接它。

   注意 `WinSizePickTarget` 排除的是**调用进程自己**（GetCurrentProcessId）：
   主程序里排除托盘/提示浮层，设置页里排除设置窗口本身。 */
#ifndef WINSIZE_PICK_H
#define WINSIZE_PICK_H

#include <windows.h>
#include "winsize_store.h"

/* 光标下的可用顶层窗口。排除：本进程 / 壳窗口（桌面、任务栏）/
   不可见 / 最小化。不可用时返回 FALSE 并置 *out = NULL（调用方提示
   「没找到窗口」，不回退前台窗口）。 */
BOOL WinSizePickTarget(POINT pt, HWND* out);

/* 目标窗口所属进程的 exe 名（如 chrome.exe）。拿不到返回 FALSE。 */
BOOL WinSizePickExe(HWND h, WCHAR* out, int cap);

/* 视觉矩形（DWM 扩展边框，失败回退窗口矩形）。 */
BOOL WinSizePickVisual(HWND h, RECT* out);

/* 窗口所在显示器的工作区（rcWork，已排除任务栏）。 */
BOOL WinSizePickWork(HWND h, RECT* out);

/* 窗口当前所在屏的 DPI（GetDpiForWindow；拿不到回 96）。 */
int  WinSizePickDpi(HWND h);

/* 一次拿全：视觉矩形（最大化/最小化按还原态反推）+ 工作区 + 该窗 DPI ->
   `out` 的 name / left / top / wDip / hDip，以及保存时的现场快照
   （dpi / maximized / cls / work）。**不采窗口标题**；物理像素能由 DIP×DPI/96 算出来，不存。
   `fromNormal`（可为 NULL）告诉调用方"这次是按还原态尺寸抓的"—— 只用于提示
   文案，不进入存储。`out->savedAt` **不由本函数填**（保持 0），由调用方填
   （`WinSizeStorePut` 会再刷新一次）。
   任一必需项（窗口矩形 / 视觉矩形 / 显示器信息 / exe 名）查询失败返回 FALSE；
   类名拿不到时留空串，不算失败。 */
BOOL WinSizePickCapture(HWND h, WinSizeEntry* out, BOOL* fromNormal);

#endif /* WINSIZE_PICK_H */
