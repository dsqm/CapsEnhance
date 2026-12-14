#include "cap.h"
#include "keymap_table.h"

#include <stdio.h>
#include <string.h>
#include <wchar.h>

/* ================= 键位映射：动作表 + 修饰模式表 =================
   **动作表不在本文件里**（在 keymap_table.h）：它是"某个键是什么意思"的唯一
   一份定义，而帮助程序（独立 exe）也要拿它画键位图 —— 两边各自 include，
   谁都不用抄一份、也就不会漂移。本文件负责的是"查询与装配"：
     · 动作表的查询接口（ActOfVk / ActOutVk / ActWordDir / ActHasFlag / ActName）
     · 修饰（和弦）模式表：模式 <-> 激活键集合
   表本身的完整理由见 keymap_table.h 顶部那段注释。 */

static const ActionDef* FindAct(int act) {
    for (int i = 0; i < ACT_N; i++)
        if (kActions[i].act == act) return &kActions[i];
    return NULL;
}

int ActOfVk(int vk) {
    if (!vk) return ACT_NONE;
    for (int i = 0; i < ACT_N; i++)
        if (kActions[i].vk && kActions[i].vk == vk) return kActions[i].act;
    return ACT_NONE;
}

int ActOutVk(int act) {
    const ActionDef* d = FindAct(act);
    return d ? d->outVk : 0;
}

int ActWordDir(int act) {
    const ActionDef* d = FindAct(act);
    if (!d || !(d->flags & ACTF_WORDJUMP)) return -1;
    return d->dir;
}

BOOL ActHasFlag(int act, unsigned flag) {
    const ActionDef* d = FindAct(act);
    return d ? ((d->flags & flag) != 0) : FALSE;
}

/* 动作的可读名，只给诊断日志用（"为什么这次没发出去"时一眼能对上按的是哪个键）。
   ACT_NONE 是"这一步没有动作"（例如只补齐不开火的那条请求），显示成 "-" 而不是
   "?" —— 日志里 "fill=-" 与 "fill=?" 一个表示"本来就没有"，一个是"认不出来的
   动作"，混用会把人引到错方向。未知动作仍返回 "?"，不做任何判定。 */
const char* ActName(int act) {
    if (act == ACT_NONE) return "-";
    const ActionDef* d = FindAct(act);
    return (d && d->name) ? d->name : "?";
}

/* ================= 修饰（和弦）模式表 ================= */

typedef struct {
    int          id;
    const char*  defKeys;   /* 激活键文本（cap.h 里单点定义）      */
    int          keys[MODE_KEY_MAX];   /* 当前生效的激活键          */
    int          nKeys;
    volatile DWORD downMask;           /* bit i = keys[i] 此刻按住（钩子线程写） */
} ModeDef;

static ModeDef kModes[MODE_COUNT] = {
    { MODE_ENHANCE, MODE_ENHANCE_KEYS_DEFAULT, { 0 }, 0, 0 },
    { MODE_SHIFT,   MODE_SHIFT_KEYS_DEFAULT,   { 0 }, 0, 0 },
};

static ModeDef* ModeOf(int mode) {
    if (mode < 0 || mode >= MODE_COUNT) return NULL;
    return &kModes[mode];
}

/* ---- 键名 -> 虚拟键 ----
   为什么要有名字表而不是只认单字符：修饰键是非打印键，配置里写不出字符，
   只能写名字（Alt / LAlt / RAlt / Ctrl / Shift / Win）。
   名字比较不区分大小写（_strnicmp）；**单字符键名也必须大小写都认** ——
   配置里用户常写大写，只认小写会让 'D' 这类键名悄悄解析不出来，见 VkOfName。 */
static const struct { const char* name; int vk; } kKeyNames[] = {
    { "alt",      VK_LMENU    },   /* 为兼容习惯：Alt = 左 Alt */
    { "lalt",     VK_LMENU    },
    { "ralt",     VK_RMENU    },
    { "ctrl",     VK_LCONTROL },
    { "control",  VK_LCONTROL },
    { "lctrl",    VK_LCONTROL },
    { "lcontrol", VK_LCONTROL },
    { "rctrl",    VK_RCONTROL },
    { "rcontrol", VK_RCONTROL },
    { "shift",    VK_LSHIFT   },
    { "lshift",   VK_LSHIFT   },
    { "rshift",   VK_RSHIFT   },
    { "win",      VK_LWIN     },
    { "lwin",     VK_LWIN     },
    { "rwin",     VK_RWIN     },
    { "space",    VK_SPACE    },
    { "tab",      VK_TAB      },
    { "enter",    VK_RETURN   },
    { "backspace",VK_BACK     },
    { "esc",      VK_ESCAPE   },
};
#define KEY_NAME_N ((int)(sizeof(kKeyNames) / sizeof(kKeyNames[0])))

static int VkOfName(const char* tok, size_t len) {
    if (len == 1) {
        char c = tok[0];
        if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 'A');
        if (c >= 'A' && c <= 'Z') return (int)c;   /* 大写单字符同样有效 */
        if (c >= '0' && c <= '9') return (int)c;
        if (c == ';') return VK_OEM_1;
        return 0;
    }
    for (int i = 0; i < KEY_NAME_N; i++) {
        if (strlen(kKeyNames[i].name) == len &&
            _strnicmp(kKeyNames[i].name, tok, len) == 0)
            return kKeyNames[i].vk;
    }
    return 0;
}

/* 解析激活键列表：逗号 / 空格 / 制表符 / '+' 都是分隔符（三种写法都常见）。
   认不出的名字**跳过并保留原表**：配置写错不该让功能整体失效。
   返回写出的键数（0 表示一个都没认出来，调用方应回退默认值）。 */
static int ParseKeys(const char* text, int* out, int cap) {
    int n = 0;
    const char* p = text;
    while (*p && n < cap) {
        while (*p == ' ' || *p == '\t' || *p == ',' || *p == '+' ||
               *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        const char* s = p;
        while (*p && *p != ' ' && *p != '\t' && *p != ',' && *p != '+' &&
               *p != '\r' && *p != '\n') p++;
        int vk = VkOfName(s, (size_t)(p - s));
        if (vk) out[n++] = vk;
    }
    return n;
}

/* 给一个模式换一套激活键。n <= 0 时不动（调用方保证回退语义）。 */
static void ModeSetKeys(int mode, const int* keys, int n) {
    ModeDef* m = ModeOf(mode);
    if (!m || n <= 0) return;
    if (n > MODE_KEY_MAX) n = MODE_KEY_MAX;
    m->nKeys = n;
    for (int i = 0; i < n; i++) m->keys[i] = keys[i];
    /* 键集合变了，旧位图不再对应任何键：清空，避免残留位指向错误的键 */
    m->downMask = 0;
}

/* 启动时装配：把 MODE_*_KEYS_DEFAULT 的文本解析成虚拟键表。
   **不读配置** —— 激活键是编译期常量（理由见 cap.h）；配置文件里若写了
   EnhanceKeys / ShiftKeys 一律忽略（配置解析器也不认这两个键名）。
   走"文本 -> 解析器"这条路的好处是：默认值本身被测试覆盖（VkOfName /
   ParseKeys 的大小写、分隔符容错都会在默认值上跑到）。 */
void KeyMapInit(void) {
    for (int i = 0; i < MODE_COUNT; i++) {
        ModeDef* m = &kModes[i];
        int keys[MODE_KEY_MAX];
        int n = ParseKeys(m->defKeys, keys, MODE_KEY_MAX);
        ModeSetKeys(i, keys, n);
    }
    /* 刻意不在这里写日志：本项目约定"启动不写日志文件"（见 main.c 的
       CapLog 注释与 WinMain 收尾）。按键位写进 C+` 记录开始时的那条
       "配置: ..." 日志，排查按键映射时一样看得到。 */
}

int ModeFindByVk(int vk) {
    if (!vk) return -1;
    for (int m = 0; m < MODE_COUNT; m++) {
        const ModeDef* d = &kModes[m];
        for (int i = 0; i < d->nKeys; i++)
            if (d->keys[i] == vk) return m;
    }
    return -1;
}

/* 钩子线程调用。位图按"键在 keys[] 里的下标"记 ——
   这样一个模式挂多个键时，松开其中一个不会误清另一个。

   **只维护"此刻按住"这一份状态**。此前还并行维护过一份"本次和弦内按下过"
   的 pendMask（门闩），但它与 downMask 同步置位、同步清除，两者恒等 ——
   于是"门闩"从未真正生效，反而引出一个真实缺陷：引擎复位（按 C）时会单独
   清 pendMask，而此时 Alt 仍按着、之后不再产生 keydown，于是本次 C 会话里
   "按住 Alt 点按"的增强补齐全部失效。
   **语义有且只有一个：模式生效 == 激活键此刻按住。** 和弦引擎在开火那一刻
   取快照（main.c 的 SnapMods），鼠标钩子判断滚轮语义时也读同一个值 ——
   两条路必须同源，否则就会出现"滚轮是增强、点按不是增强"这种割裂。 */
void ModeKeyEvent(int mode, int vk, BOOL down) {
    ModeDef* m = ModeOf(mode);
    if (!m) return;
    for (int i = 0; i < m->nKeys; i++) {
        if (m->keys[i] != vk) continue;
        DWORD bit = (DWORD)1 << i;
        if (down) m->downMask |= bit;
        else      m->downMask &= ~bit;
        return;
    }
}

BOOL ModeDown(int mode) {
    const ModeDef* m = ModeOf(mode);
    return m ? (m->downMask != 0) : FALSE;
}

void ModeResetAll(void) {
    for (int i = 0; i < MODE_COUNT; i++) kModes[i].downMask = 0;
}

int ModeKeyCount(int mode) {
    const ModeDef* m = ModeOf(mode);
    return m ? m->nKeys : 0;
}

int ModeKeyAt(int mode, int i) {
    const ModeDef* m = ModeOf(mode);
    if (!m || i < 0 || i >= m->nKeys) return 0;
    return m->keys[i];
}

/* 该虚拟键最简短的名字（"ctrl" 比 "lcontrol" 可读）；无则 -1。 */
static int ShortestNameIdx(int vk) {
    int best = -1; size_t bestLen = 0;
    for (int k = 0; k < KEY_NAME_N; k++) {
        if (kKeyNames[k].vk != vk) continue;
        size_t l = strlen(kKeyNames[k].name);
        if (best < 0 || l < bestLen) { best = k; bestLen = l; }
    }
    return best;
}

/* 虚拟键 -> 可读文本（"Alt" / "D" / "vk5B"）。 */
static void VkText(int vk, WCHAR* out, size_t cap) {
    int k = ShortestNameIdx(vk);
    if (k >= 0) {
        WCHAR nm[32];
        MultiByteToWideChar(CP_ACP, 0, kKeyNames[k].name, -1, nm, 32);
        if (nm[0] >= L'a' && nm[0] <= L'z') nm[0] = (WCHAR)(nm[0] - L'a' + L'A');
        _snwprintf_s(out, cap, _TRUNCATE, L"%s", nm);
    } else if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        _snwprintf_s(out, cap, _TRUNCATE, L"%c", (WCHAR)vk);
    } else {
        _snwprintf_s(out, cap, _TRUNCATE, L"vk%02X", vk);
    }
}

/* 虚拟键 -> 日志用的 ASCII 名字（"ALT" / "D" / "VK5B"）。
   单独一份而不是复用 VkText：日志走的是 UTF-8 字节流，见 main.c 里
   "日志里不要用 %S 打宽字符串"那条 —— 这里直接产出窄字符，调用点不必再转。 */
void VkNameA(int vk, char* out, size_t cap) {
    if (!out || !cap) return;
    int k = ShortestNameIdx(vk);
    if (k >= 0) {
        _snprintf_s(out, cap, _TRUNCATE, "%s", kKeyNames[k].name);
        for (char* p = out; *p; p++)
            if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
    } else if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        _snprintf_s(out, cap, _TRUNCATE, "%c", (char)vk);
    } else {
        _snprintf_s(out, cap, _TRUNCATE, "VK%02X", vk);
    }
}

/* 拼可读文本，便于日志与测试断言（默认增强模式 -> "Alt"）。 */
int ModeKeysText(int mode, WCHAR* out, size_t cap) {
    const ModeDef* m = ModeOf(mode);
    if (!out || cap == 0) return 0;
    out[0] = 0;
    if (!m) return 0;
    WCHAR* w = out;
    size_t left = cap;
    for (int i = 0; i < m->nKeys; i++) {
        WCHAR one[48];
        VkText(m->keys[i], one, 48);
        int wrote = _snwprintf_s(w, left, _TRUNCATE,
                                 (i == 0) ? L"%s" : L", %s", one);
        if (wrote < 0) break;                 /* 缓冲截断：停下即可 */
        w += wrote; left -= (size_t)wrote;
    }
    return m->nKeys;
}
