/* ================= 窗口大小记忆：动作执行（只进主程序） =================
   对外只有一个入口：WinSizeRun(pt, save)。save=TRUE 保存光标所指窗口的
   大小，FALSE 还原它。测量、SetWindowPos、回读校验、提示与日志都在
   winsize.c 内部；"找窗口 / 视觉边界 / 工作区"那几条规则在 winsize_pick.c
   （设置页也用同一份）。

   为什么和 winsize_store.c 分开：模型/存储要能被设置程序链接
   （settings.exe 只链 settings.c + config.c + winsize_pick.c + winsize_store.c，
   拿不到主程序的 toast 与动作状态），而这里会弹提示、碰真实窗口、写诊断日志
   —— 两边依赖完全不同，混在一起设置程序就链不动了。

   ★ 本函数只允许在 act.c 的**执行线程**上调用：SetWindowPos 会等对方
   窗口过程处理完位置变化，对方卡住就能把调用者拖住；主线程是低级键盘
   钩子的宿主，被占住就会丢钩子（见 act.c 文件头）。 */
#ifndef WINSIZE_H
#define WINSIZE_H

#include <windows.h>

void WinSizeRun(POINT pt, BOOL save);

#endif /* WINSIZE_H */
