/* ============================================================
   CapsEnhanceSettings.exe 的内部头：`Field` 行定义与设置窗口共享声明。
   历史上尺寸选取窗曾是第二个编译单元、共用这个头；选取窗归档后，头文件保留，
   避免大改表单代码。不对其它 exe 暴露（本体 / 帮助都不该 include 它）。
   ============================================================ */
#pragma once
#include "cap.h"

/* ---------- 控件 ID ----------
   两个编译单元共用：主文件按 id 建控件 / 落位，尺寸选取窗按 id 认按钮与
   它对应的那对输入框。放在共享头里，免得两边各抄一份数字（抄歪了就是
   "按钮没反应"这种查半天的错）。 */
/* ---- 控件 ID ---- */
#define IDC_SAVEONLY 101   /* 只保存不重启 */
#define IDC_STATUS  105
#define IDC_SAVE    102    /* 保存并重启 */
#define IDC_RELOAD  103
#define IDC_EXIT    104
#define IDC_TAB     120   /* 页签条（换页在 WndProc 的 WM_NOTIFY / TCN_SELCHANGE） */
#define IDC_HEADER  121   /* 顶部"窗框"托盘 */
#define IDC_FOOTER  122   /* 底部"窗框"托盘（hMenu 传 NULL 的窗口控件 ID 是 0，
                             会撞上"段头 id 为 0"这类查询 —— 必须给正式 ID） */
#define IDC_FORM    123   /* 承载窗：全部表单控件的父窗口（纯容器，滚动只挪它） */
#define IDC_GROUP0  400   /* 常规页段头（每段一个 STATIC，见 kFields 的 group 列） */
#define GROUP_MAX   8     /* 段数上限；超出的段不带头（数据里目前 6 段，纯保底） */

#define IDC_RUN_ADMIN  200
#define IDC_LOG_KB     201
#define IDC_STEPS      202
#define IDC_OVER_CTRL  203
#define IDC_WMUL       204
#define IDC_INTERVAL   205
#define IDC_FASTMS     206
#define IDC_HMUL       207
#define IDC_SCI        208
#define IDC_IME_CAPS   209
#define IDC_IME_LSHF   210
#define IDC_IME_RSHF   211
#define IDC_HYPER      226   /* 勾选框：Hyper 透传（HyperPassthrough） */
/* 窗口信息弹窗（C+F5）的字体三行：字体名（文本）/ 字号 / 选择字体…（按钮） */
#define IDC_INFO_FONT    212
#define IDC_INFO_FSIZE   213
#define IDC_INFO_FONTBTN 214

/* 提示浮层：超级复制（Caps+C）与窗口大小（Caps+Alt+D / Caps+D）共用一个
   ToastShow，所以几何 / 字体 / 停留时长属于**公共提示**（常规页的「提示浮层」
   段）；只有显示量（行数 / 字数 / 计数 / 去尾）留在「超级复制」页。
   一次占 227..239，中间不跳号，方便一眼看出这一段的归属。
   （239 = 字号，是后来补的一行；排在末尾就不必动既有的那些 id。） */
#define IDC_COPY_STAY      227
#define IDC_COPY_FAILSTAY  228
#define IDC_COPY_POS       229
#define IDC_COPY_WMAX      230
#define IDC_COPY_ALPHA     231
#define IDC_COPY_RADIUS    232
#define IDC_COPY_FONT      233
#define IDC_COPY_FONTBTN   234
#define IDC_COPY_MAXLINES  235
#define IDC_COPY_MAXCHARS  236
#define IDC_COPY_SHOWCOUNT 237
#define IDC_COPY_STRIPTAIL 238
#define IDC_COPY_FSIZE     239

/* 窗口信息弹窗「常用」视图的字段编排：子段头 / 有序列表 / 添加… / 删除 / 上移 / 下移
   —— 列表与四颗按钮的 id 必须连排（Layout 的显隐轮按 ADD..DOWN 扫一段）。 */
#define IDC_CMN_HEAD 215
#define IDC_CMN_LIST 216
#define IDC_CMN_ADD  217
#define IDC_CMN_DEL  218
#define IDC_CMN_UP   219
#define IDC_CMN_DOWN 220
#define IDC_CMN_RESET 221        /* 常用字段：恢复默认那 11 项 */

/* 五份名单各一组：列表框 / 输入框 / 添加 / 删除 / 标题 / 选取窗口 */
#define IDC_LIST0  300
#define IDC_NAME0  301
#define IDC_ADD0   302
#define IDC_DEL0   303
#define IDC_LAB0   304
#define LIST_STRIDE 10

/* 「窗口大小」页（第五页）：这些控件不进 kFields / kLists（它们读写的是
   WindowSizes.ini，不是 CapsEnhance.ini 的配置项），显隐与落位在 Layout 里
   手写一段。
   ★ 号段必须避开 kFields 的**派生 id**：标签 = id+500（500..739）、单位 =
   id+600（800..839），所以 700..739 早被占了。240..257 是这段唯一干净的空档
   （配置项到 239 为止，名单从 300 起）。 */
#define IDC_WS_FILTER     240   /* 搜索框（按程序名子串过滤） */
#define IDC_WS_SEARCH_LAB 241
#define IDC_WS_LIST       243   /* 条目列表（按保存时间倒序；owner-draw 自绘列） */
#define IDC_WS_L          244   /* 左 %（EDIT，一位小数） */
#define IDC_WS_T          245   /* 上 % */
#define IDC_WS_R          246   /* 宽（DIP，整数） */
#define IDC_WS_B          247   /* 高（DIP，整数） */
#define IDC_WS_L_LAB      248   /* 四个输入框的标签 */
#define IDC_WS_T_LAB      249
#define IDC_WS_R_LAB      250
#define IDC_WS_B_LAB      251
#define IDC_WS_CALC       252   /* 只读换算结果：= 1512 × 907（按主显示器工作区） */
#define IDC_WS_TIME       253   /* 只读保存时间 */
#define IDC_WS_PICK       254   /* 从当前窗口重新抓取（新增 / 覆盖选中） */
#define IDC_WS_DEL        255
#define IDC_WS_CLEAR      256
#define IDC_WS_PATH       257   /* WinSizeStorePath() 的完整路径（只读） */
/* 列头：程序名 / 左 % / 上 % / 宽×高(DIP) / 实际大小 / 保存时间，各一个 STATIC。
   列位不在这里定，统一由 settings.c 的 WsColumns 算（与自绘数据行同一份 x）。 */
#define IDC_WS_HEAD0      258
#define WS_COL_N          6     /* 列头个数 = 列数（258..263） */
#define IDC_WS_NOTE       264   /* 列表下的说明（小一号灰字） */
#define IDC_WS_RESTOREPOS 265   /* 还原窗口位置（kFields 行：只改尺寸 / 连位置一起还原） */

/* ---------- 字段表的一行（定义在 settings.c） ----------
   加一个配置项 = kFields 里加一行（另两处是 config.c 的 kCfg 表与 README 的
   配置表）。`cfg` 列指向 config.c 的配置项编号：Load / Save 按它直取直写，
   **没有分支**；值域也从那边取（InitFieldRanges），这里不写第二份。
   标签只写中文说明 —— ini 里的键名属于配置文件的内部拼法，界面不重复；
   数值单位（KB / 毫秒 …）单独一列，显示在输入框右侧。
   group 一列是**归属段**（例如「通用」「滚动」「输入法」）：
   每段第一行渲染一个半粗段头，同一段的行必须连排（段头按"换段"渲染）。
   isText 之所以要单独一位：文本行没有 min/max，也不该走"只能填数字"那条
   校验 —— 用 isBool 的三态去编码就会在校验分支里冒出 `if (isBool == 2)`
   这种暗号。 */
typedef struct {
    int          id;
    int          cfg;       /* 对应的 CFG_* 编号；-1 = 纯界面控件（按钮） */
    const WCHAR* label;
    const WCHAR* unit;      /* 数值单位，显示在输入框右侧；勾选框与文本框为 NULL */
    int          isBool;    /* 1 = 勾选框，0 = 输入框 */
    int          isText;    /* 1 = **文本**输入框（路径这类值）；与 isBool 互斥 */
    int          isBtn;     /* 1 = 按钮（label 就是按钮上的字） */
    int          min, max;  /* 值域**不在这里写第二份**：来自 config.c 的表 */
    const WCHAR* group;     /* 归属段名（段头文字就是它） */
} Field;

/* ---- 主窗口侧（settings.c 定义）---- */
extern HWND  g_hwnd;        /* 设置窗口 */
extern int   g_dpi;         /* 当前窗口 DPI（96 = 100%） */
extern HFONT g_font;        /* 系统消息字体（按 DPI 取） */
extern HFONT g_fontHead;    /* 段头 / 选中页签字体：同族 + 真 Bold（见 MakeFont） */

void SetStatus(const WCHAR* fmt, ...);
void UpdateDirty(void);          /* 重新判定"有未保存改动"：与基线比对（装载期自动屏蔽） */
BOOL ReadIntField(HWND edit, const Field* f, int* out);
void SetIntField(HWND edit, int v);
