#include "app.h"
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>

#define WM_APP_VK (WM_APP + 1)
#define WM_APP_DO (WM_APP + 2)

enum {
    ID_DIR_LABEL = 100, ID_DIR_EDIT, ID_BROWSE, ID_LANG, ID_ABOUT, ID_GAMEDAT,
    ID_GRP_STATE, ID_L_PATCH, ID_V_PATCH, ID_L_DXVK, ID_V_DXVK, ID_L_GPUS, ID_V_GPUS, ID_L_GPUPREF, ID_V_GPUPREF,
    ID_INSTALL, ID_TOGGLE, ID_UNINSTALL, ID_DXVK, ID_GPUPREF, ID_NOTICE,
    ID_GRP_LAST, ID_LAST1, ID_LAST2, ID_CHART, ID_LOG,
    ID_HUD, ID_LAST3, ID_LINE0, ID_MAX = 200
};

enum { A_INSTALL, A_UNINSTALL, A_ON, A_OFF, A_DXVK_ON, A_DXVK_OFF, A_DEFAULTS, A_SET, A_COUNT };
static const WCHAR *const ACTION_NAMES[A_COUNT] = {L"install", L"uninstall", L"on", L"off", L"dxvk-on", L"dxvk-off",
                                                  L"defaults", L"set"};

typedef struct {
    int gamedat;
    DWORD stamp;
    int dll, plugin, same;
    WCHAR ver[24], date[32];
    DWORD vernum;
    int ini, enabled, legacy_off;
    int d3d9, hud;
    int writable;
    int gpupref;
    int game_ini;
    int home_dll;
    int guard;
} State;

static HINSTANCE g_inst;
static HWND g_wnd;
static WCHAR g_dir[MAX_PATH];
static HFONT g_font, g_bold, g_small;
static int g_dpi = 96;
static VkInfo g_vk;
static HwGpu g_hw[8];
static int g_hw_n, g_ucrt, g_elevated, g_running, g_launcher;
static DWORD g_build;
static const char *g_wine;
static FpsLog g_fps;
static State g_st;
static COLORREF g_color[ID_MAX];
static int g_quit, g_do = -1, g_val, g_dxvk_arg = -1, g_exit;
static char g_key[64];
static HANDLE g_logfile = INVALID_HANDLE_VALUE;

#define S(x) MulDiv((x), g_dpi, 96)
#define C_DEFAULT CLR_INVALID
#define C_GREEN RGB(0, 128, 0)
#define C_RED RGB(192, 0, 0)
#define C_ORANGE RGB(176, 96, 0)
#define C_GRAY GetSysColor(COLOR_GRAYTEXT)

void app_log(const WCHAR *fmt, ...)
{
    static WCHAR msg[1100], line[1200];
    static char u[3600];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfW(msg, fmt, ap);
    va_end(ap);
    SYSTEMTIME st;
    GetLocalTime(&st);
    wsprintfW(line, L"%02u:%02u:%02u  %s\r\n", st.wHour, st.wMinute, st.wSecond, msg);
    HWND ed = g_wnd ? GetDlgItem(g_wnd, ID_LOG) : NULL;
    if (ed) {
        int n = GetWindowTextLengthW(ed);
        SendMessageW(ed, EM_SETSEL, n, n);
        SendMessageW(ed, EM_REPLACESEL, FALSE, (LPARAM)line);
    }
    if (g_logfile != INVALID_HANDLE_VALUE) {
        int m = WideCharToMultiByte(CP_UTF8, 0, line, -1, u, sizeof u, NULL, NULL);
        DWORD wr;
        if (m > 1)
            WriteFile(g_logfile, u, (DWORD)m - 1, &wr, NULL);
    }
}

static HWND add(const WCHAR *cls, DWORD style, DWORD ex, int x, int y, int w, int h, int id, HFONT f)
{
    HWND c = CreateWindowExW(ex, cls, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | style, S(x), S(y), S(w), S(h),
                             g_wnd, (HMENU)(INT_PTR)id, g_inst, NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)f, FALSE);
    return c;
}

static void set_text(int id, const WCHAR *s, COLORREF c)
{
    WCHAR old[1024];
    HWND h = GetDlgItem(g_wnd, id);
    GetWindowTextW(h, old, 1024);
    if (lstrcmpW(old, s) != 0)
        SetWindowTextW(h, s);
    if (g_color[id] != c) {
        g_color[id] = c;
        InvalidateRect(h, NULL, TRUE);
    }
}

static void enable(int id, int on)
{
    EnableWindow(GetDlgItem(g_wnd, id), on);
}

#define LX 12
#define LW 470
#define CLIENT_W (LX + LW + LX)
#define CLIENT_H 682

static void create_controls(void)
{
    add(L"STATIC", SS_LEFT, 0, LX, 92, LW, 18, ID_GRP_STATE, g_bold);
    add(L"STATIC", SS_ETCHEDHORZ, 0, LX, 111, LW, 2, ID_LINE0, g_font);
    add(L"STATIC", SS_LEFT, 0, LX, 400, LW, 18, ID_GRP_LAST, g_bold);
    add(L"STATIC", SS_ETCHEDHORZ, 0, LX, 419, LW, 2, ID_LINE0 + 1, g_font);

    add(L"STATIC", SS_LEFT, 0, LX, 14, 200, 18, ID_DIR_LABEL, g_bold);
    add(L"BUTTON", BS_PUSHBUTTON | WS_TABSTOP, 0, LX + LW - 184, 8, 92, 25, ID_LANG, g_font);
    add(L"BUTTON", BS_PUSHBUTTON | WS_TABSTOP, 0, LX + LW - 88, 8, 88, 25, ID_ABOUT, g_font);
    add(L"EDIT", ES_READONLY | ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, LX, 39, LW - 96, 25, ID_DIR_EDIT, g_font);
    add(L"BUTTON", BS_PUSHBUTTON | WS_TABSTOP, 0, LX + LW - 88, 39, 88, 25, ID_BROWSE, g_font);
    add(L"STATIC", SS_LEFT | SS_NOPREFIX, 0, LX, 70, LW, 18, ID_GAMEDAT, g_font);

    int lx = LX + 12, vx = LX + 112, vw = LW - 124;
    add(L"STATIC", SS_LEFT, 0, lx, 116, 98, 18, ID_L_PATCH, g_font);
    add(L"STATIC", SS_LEFT | SS_NOPREFIX, 0, vx, 116, vw, 48, ID_V_PATCH, g_font);
    add(L"STATIC", SS_LEFT, 0, lx, 166, 98, 18, ID_L_DXVK, g_font);
    add(L"STATIC", SS_LEFT | SS_NOPREFIX, 0, vx, 166, vw, 32, ID_V_DXVK, g_font);
    add(L"STATIC", SS_LEFT, 0, lx, 200, 98, 18, ID_L_GPUS, g_font);
    add(L"STATIC", SS_LEFT | SS_NOPREFIX, 0, vx, 200, vw, 46, ID_V_GPUS, g_font);
    add(L"STATIC", SS_LEFT, 0, lx, 248, 98, 18, ID_L_GPUPREF, g_font);
    add(L"STATIC", SS_LEFT | SS_NOPREFIX, 0, vx, 248, vw, 18, ID_V_GPUPREF, g_font);

    int bw = (LW - 8) / 3;
    add(L"BUTTON", BS_PUSHBUTTON | WS_TABSTOP, 0, LX, 272, bw, 28, ID_INSTALL, g_font);
    add(L"BUTTON", BS_PUSHBUTTON | WS_TABSTOP, 0, LX + bw + 4, 272, bw, 28, ID_TOGGLE, g_font);
    add(L"BUTTON", BS_PUSHBUTTON | WS_TABSTOP, 0, LX + 2 * (bw + 4), 272, LW - 2 * (bw + 4), 28, ID_UNINSTALL, g_font);
    add(L"BUTTON", BS_PUSHBUTTON | WS_TABSTOP, 0, LX, 304, bw, 28, ID_DXVK, g_font);
    add(L"BUTTON", BS_PUSHBUTTON | WS_TABSTOP, 0, LX + bw + 4, 304, LW - bw - 4, 28, ID_GPUPREF, g_font);
    add(L"BUTTON", BS_CHECKBOX | WS_TABSTOP, 0, LX + 2, 338, LW - 4, 20, ID_HUD, g_font);
    add(L"STATIC", SS_LEFT | SS_NOPREFIX, 0, LX, 364, LW, 32, ID_NOTICE, g_font);

    add(L"STATIC", SS_LEFT | SS_NOPREFIX, 0, LX + 12, 424, LW - 24, 18, ID_LAST1, g_font);
    add(L"STATIC", SS_LEFT | SS_NOPREFIX, 0, LX + 12, 442, LW - 24, 18, ID_LAST2, g_font);
    add(L"STATIC", SS_LEFT | SS_NOPREFIX, 0, LX + 12, 460, LW - 24, 30, ID_LAST3, g_small);
    add(L"STATIC", SS_OWNERDRAW, 0, LX + 12, 492, LW - 24, 78, ID_CHART, g_small);
    HWND log = add(L"EDIT", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, WS_EX_CLIENTEDGE, LX, 576, LW,
                   94, ID_LOG, g_small);
    SendMessageW(log, EM_SETLIMITTEXT, 1 << 20, 0);
}

static void apply_texts(void)
{
    WCHAR t[256];
    w_fmt(t, 256, T(T_TITLE), TURBO_VER_WSTR);
    SetWindowTextW(g_wnd, t);
    static const struct {
        int id, text;
    } fixed[] = {
        {ID_DIR_LABEL, T_DIR}, {ID_BROWSE, T_BROWSE}, {ID_LANG, T_LANG}, {ID_ABOUT, T_ABOUT},
        {ID_GRP_STATE, T_GRP_STATE}, {ID_L_PATCH, T_L_PATCH}, {ID_L_DXVK, T_L_DXVK}, {ID_L_GPUS, T_L_GPUS},
        {ID_L_GPUPREF, T_L_GPUPREF}, {ID_UNINSTALL, T_B_UNINSTALL}, {ID_GRP_LAST, T_GRP_LAST}, {ID_HUD, T_S_HUD},
    };
    for (unsigned i = 0; i < sizeof fixed / sizeof fixed[0]; i++)
        SetDlgItemTextW(g_wnd, fixed[i].id, T(fixed[i].text));
}

static const WCHAR *vk_ver(DWORD v, WCHAR *out)
{
    wsprintfW(out, L"%lu.%lu", (unsigned long)(v >> 22), (unsigned long)((v >> 12) & 0x3ff));
    return out;
}

static void gpu_text(WCHAR *out, int cap)
{
    WCHAR line[300], st[160], v[16];
    int used[8] = {0}, lines = 0;
    out[0] = 0;
    if (!g_vk.done && !g_hw_n) {
        lstrcpynW(out, T(T_VK_WAIT), cap);
        return;
    }
    for (int i = 0; i <= g_hw_n + g_vk.n && lines < 3; i++) {
        const WCHAR *name;
        VkGpu *g = NULL;
        if (i < g_hw_n) {
            name = g_hw[i].name;
            for (int k = 0; k < g_vk.n && !g; k++)
                if (!used[k] && g_vk.gpu[k].vendor == g_hw[i].vendor && g_vk.gpu[k].device == g_hw[i].device)
                    g = &g_vk.gpu[k], used[k] = 1;
        } else if (i - g_hw_n < g_vk.n) {
            if (used[i - g_hw_n])
                continue;
            g = &g_vk.gpu[i - g_hw_n];
            name = g->name;
        } else {
            break;
        }
        if (!g_vk.done)
            lstrcpyW(st, T(T_VK_WAIT));
        else if (!g)
            lstrcpyW(st, T(T_VK_NO));
        else
            w_fmt(st, 160, T(g->type == 4 ? T_VK_CPU : g->api >= VK_13 ? T_VK_FIT : T_VK_LOW), vk_ver(g->api, v));
        w_fmt(line, 300, L"%s — %s", name, st);
        if (out[0])
            w_cat(out, cap, L"\r\n");
        w_cat(out, cap, line);
        lines++;
    }
    if (g_vk.done && lines < 3) {
        WCHAR why[160] = L"";
        if (g_vk.result < 0)
            w_fmt(why, 160, T(T_VK_FAIL), g_vk.err);
        else if (g_vk.result == 1 && !g_vk.n)
            lstrcpyW(why, T(T_VK_OLDLOADER));
        else if (g_vk.result == 2 && !g_vk.n)
            lstrcpyW(why, T(T_VK_NONE));
        if (why[0]) {
            if (out[0])
                w_cat(out, cap, L"\r\n");
            w_cat(out, cap, why);
        }
    }
}

static void fmt_when(const FILETIME *ft, WCHAR *out)
{
    FILETIME lt;
    SYSTEMTIME st;
    out[0] = 0;
    if (FileTimeToLocalFileTime(ft, &lt) && FileTimeToSystemTime(&lt, &st))
        wsprintfW(out, g_lang ? L"%04u-%02u-%02u %02u:%02u" : L"%02u.%02u.%04u %02u:%02u",
                  g_lang ? st.wYear : st.wDay, st.wMonth, g_lang ? st.wDay : st.wYear, st.wHour, st.wMinute);
}

static void last_game_text(void)
{
    WCHAR l1[400], l2[300], when[40], dur[40], patch[40], a[16], b[16], c[16];
    fpslog_read(g_dir, &g_fps);
    set_text(ID_LAST3, L"", C_DEFAULT);
    if (!g_fps.have) {
        set_text(ID_LAST1, T(T_L_NOLOG), C_GRAY);
        set_text(ID_LAST2, L"", C_DEFAULT);
    } else {
        if (g_running)
            lstrcpyW(when, T(T_L_LIVE));
        else
            fmt_when(&g_fps.when, when);
        if (!g_fps.sel_n) {
            w_fmt(l1, 400, T(T_L_NOMATCH), when);
            set_text(ID_LAST1, l1, C_DEFAULT);
            set_text(ID_LAST2, L"", C_DEFAULT);
        } else {
            int secs = g_fps.sel_n * 5;
            if (secs >= 60)
                w_fmt(dur, 40, T(T_DUR_MS), secs / 60, secs % 60);
            else
                w_fmt(dur, 40, T(T_DUR_S), secs);
            lstrcpyW(patch, g_fps.enabled < 0 ? L"?" : T(g_fps.enabled ? T_ON : T_OFF));
            if (g_fps.ver[0]) {
                w_cat(patch, 40, L" ");
                w_cat(patch, 40, g_fps.ver);
            }
            w_fmt(l1, 400, T(T_L_HEAD), when, dur, patch,
                  T(g_fps.renderer == 2 ? T_R_DXVK : g_fps.renderer == 1 ? T_R_D3D9 : T_R_UNKNOWN));
            if (g_fps.matches > 1) {
                WCHAR m[80];
                w_fmt(m, 80, T(T_L_MATCHES), g_fps.matches);
                w_cat(l1, 400, m);
            }
            w_num1(a, g_fps.avg);
            if (g_fps.worst_min >= 0)
                w_num1(b, g_fps.worst_min);
            else
                lstrcpyW(b, L"—");
            w_num1(c, g_fps.worst5);
            w_fmt(l2, 300, T(T_L_FPS), a, b, c);
            set_text(ID_LAST1, l1, C_DEFAULT);
            set_text(ID_LAST2, l2, C_DEFAULT);
            if (g_fps.f50_have) {
                WCHAR l3[400], m1[16], m2[16], m3[16], m4[16];
                w_num1(m1, g_fps.f50_med);
                w_num1(m2, g_fps.f50_p5);
                w_num1(m3, g_fps.f50_p1);
                w_num1(m4, g_fps.f50_min);
                w_fmt(l3, 400, T(T_L_FPS50), m1, m2, m3, m4, (int)(g_fps.f50_lt30 + 0.5), (int)(g_fps.f50_lt25 + 0.5),
                      (int)(g_fps.f50_lt20 + 0.5), g_fps.f50_worst1s);
                set_text(ID_LAST3, l3, C_DEFAULT);
            } else if (!g_fps.f50_csv) {
                set_text(ID_LAST3, T(T_L_NO50), C_GRAY);
            }
        }
    }
    InvalidateRect(GetDlgItem(g_wnd, ID_CHART), NULL, TRUE);
}

static void refresh(void)
{
    WCHAR p[MAX_PATH], t[1024], a[200];
    State *s = &g_st;
    memset(s, 0, sizeof *s);
    s->gpupref = -1;
    SetDlgItemTextW(g_wnd, ID_DIR_EDIT, g_dir[0] ? g_dir : T(T_NODIR));
    path_join(p, g_dir, L"game.dat");
    s->gamedat = g_dir[0] && file_exists(p);
    s->stamp = s->gamedat ? pe_stamp(p) : 0;
    g_running = s->gamedat && game_running(g_dir);
    if (!s->gamedat)
        set_text(ID_GAMEDAT, g_dir[0] ? T(T_GD_MISSING) : L"", C_RED);
    else if (s->stamp == GAME_STAMP)
        set_text(ID_GAMEDAT, T(T_GD_OK), C_GREEN);
    else {
        w_fmt(t, 1024, T(T_GD_OTHER), (unsigned)s->stamp);
        set_text(ID_GAMEDAT, t, C_ORANGE);
    }

    if (s->gamedat) {
        path_join(p, g_dir, L"dinput8.dll");
        s->dll = dll_info(p, s->ver, &s->vernum, &s->same, s->date);
        if (s->dll != 1)
            s->plugin = plugin_info(g_dir, s->ver, &s->vernum, &s->same, s->date);
        s->ini = ini_present(g_dir);
        s->enabled = ini_value(g_dir, "Enabled", 1);
        s->legacy_off = s->ini && ini_legacy_off(g_dir);
        s->d3d9 = d3d9_state(g_dir);
        s->hud = conf_hud(g_dir);
        s->writable = g_running || dir_writable(g_dir);
        s->gpupref = gpupref_get(g_dir);
        path_join(p, g_dir, L"rotwk_turbo.ini");
        s->game_ini = file_exists(p);
        WCHAR h[MAX_PATH];
        if (home_dir(h)) {
            path_join(p, h, L"dinput8.dll");
            s->home_dll = file_exists(p);
        }
    }
    s->guard = guard_running() ? 2 : guard_registered() ? 1 : 0;
    int active = s->dll == 1 || s->plugin != 0;
    int modern = active && s->vernum >= VERNUM_ENABLED_KEY;
    int on = modern ? s->enabled != 0 : !s->legacy_off;
    int guardable = !g_wine && (g_launcher || s->guard);

    COLORREF pc = C_DEFAULT;
    if (!active && s->dll == 0 && s->home_dll && s->gamedat) {
        lstrcpyW(t, T(T_P_REMOVED));
        w_cat(t, 1024, T(s->guard == 2 ? T_P_BACK_SOON : T_P_BACK_INSTALL));
        pc = C_ORANGE;
    } else if (!active && s->dll == 0) {
        lstrcpyW(t, T(T_P_NONE));
    } else if (!active && s->dll == 2) {
        lstrcpyW(t, T(T_P_FOREIGN));
        pc = C_ORANGE;
    } else {
        if (s->vernum)
            w_fmt(t, 1024, T(T_P_VER), s->ver);
        else
            w_fmt(t, 1024, T(T_P_LEGACY), s->date);
        if (s->plugin)
            w_cat(t, 1024, s->plugin == 1 ? L" (mss\\rotwk_turbo.asi)" : L" (dsound.dll)");
        w_cat(t, 1024, L", ");
        if (s->same)
            lstrcpyW(a, T(T_P_CURRENT));
        else if (s->vernum < TURBO_VERNUM)
            w_fmt(a, 200, T(T_P_OLDER), TURBO_VER_WSTR);
        else if (s->vernum > TURBO_VERNUM)
            w_fmt(a, 200, T(T_P_NEWER), TURBO_VER_WSTR);
        else
            lstrcpyW(a, T(T_P_OTHER));
        w_cat(t, 1024, a);
        w_cat(t, 1024, L" — ");
        w_cat(t, 1024, T(on ? T_P_ON : T_P_OFF));
        pc = on && s->same ? C_GREEN : C_ORANGE;
        if (s->dll == 1 && guardable && s->vernum >= VERNUM_HOME) {
            w_cat(t, 1024, L"\r\n");
            w_cat(t, 1024, T(s->guard == 2 ? T_P_GUARDED : T_P_UNGUARDED));
            if (s->guard != 2)
                pc = C_ORANGE;
        }
    }
    set_text(ID_V_PATCH, t, pc);

    if (s->d3d9 == 1)
        w_fmt(t, 1024, T(T_D_OURS), DXVK_VERSION);
    else
        lstrcpyW(t, T(s->d3d9 == 2 ? T_D_FOREIGN : T_D_NONE));
    if (s->d3d9 != 1 && g_vk.done)
        w_cat(t, 1024, T(g_vk.result == 0 ? T_D_CAN : T_D_CANT));
    set_text(ID_V_DXVK, t, s->d3d9 == 1 ? C_GREEN : C_DEFAULT);
    gpu_text(t, 1024);
    set_text(ID_V_GPUS, t, C_DEFAULT);
    int two = g_hw_n >= 2, prefs = two && g_build >= 17134 && !g_wine;
    if (prefs)
        lstrcpyW(t, T(s->gpupref == 2 ? T_G_HIGH : s->gpupref == 1 ? T_G_SAVE : T_G_AUTO));
    else
        lstrcpyW(t, T(two ? T_G_OLDWIN : T_G_ONE));
    set_text(ID_V_GPUPREF, t, prefs && s->gpupref == 2 ? C_GREEN : C_DEFAULT);
    ShowWindow(GetDlgItem(g_wnd, ID_GPUPREF), prefs ? SW_SHOW : SW_HIDE);
    SetDlgItemTextW(g_wnd, ID_GPUPREF, T(s->gpupref == 2 ? T_B_GPU_AUTO : T_B_GPU_HIGH));

    int free_ = s->gamedat && !g_running;
    int havefiles = kit_files_present();
    if (s->dll != 1)
        lstrcpyW(t, T(T_B_INSTALL));
    else if (!s->same && s->vernum < TURBO_VERNUM)
        w_fmt(t, 1024, T(T_B_UPDATE), TURBO_VER_WSTR);
    else
        lstrcpyW(t, T(T_B_REINSTALL));
    SetDlgItemTextW(g_wnd, ID_INSTALL, t);
    enable(ID_INSTALL, free_ && g_vk.done && g_ucrt && havefiles);
    SetDlgItemTextW(g_wnd, ID_TOGGLE, T(on ? T_B_OFF : T_B_ON));
    enable(ID_TOGGLE, free_ && modern);
    enable(ID_UNINSTALL, free_ && (s->dll == 1 || s->game_ini || s->d3d9 == 1 || s->home_dll || s->guard));
    SetDlgItemTextW(g_wnd, ID_DXVK, T(s->d3d9 == 1 ? T_B_DXVK_OFF : T_B_DXVK_ON));
    enable(ID_DXVK, free_ && active && s->vernum >= VERNUM_HOME &&
                        (s->d3d9 == 1 || (g_vk.done && g_vk.result == 0 && havefiles)));
    enable(ID_GPUPREF, free_);
    CheckDlgButton(g_wnd, ID_HUD, s->hud > 0 ? BST_CHECKED : BST_UNCHECKED);
    enable(ID_HUD, free_ && modern && s->d3d9 == 1 && s->hud >= 0);

    if (!havefiles)
        set_text(ID_NOTICE, T(T_N_NOFILES), C_RED);
    else if (g_running)
        set_text(ID_NOTICE, T(T_N_RUNNING), C_RED);
    else if (s->gamedat && !g_ucrt)
        set_text(ID_NOTICE, T(T_N_UCRT), C_RED);
    else if (active && !modern)
        set_text(ID_NOTICE, T(T_N_UPDATE), C_ORANGE);
    else if (active && s->vernum < VERNUM_HOME)
        set_text(ID_NOTICE, T(T_N_UPDATE17), C_ORANGE);
    else if (s->gamedat && !s->writable && !g_elevated)
        set_text(ID_NOTICE, T(T_N_ADMIN), C_ORANGE);
    else
        set_text(ID_NOTICE, L"", C_DEFAULT);
    last_game_text();
}

static void draw_chart(HDC dc, RECT r)
{
    FillRect(dc, &r, GetSysColorBrush(COLOR_WINDOW));
    FrameRect(dc, &r, GetSysColorBrush(COLOR_BTNSHADOW));
    SetBkMode(dc, TRANSPARENT);
    SelectObject(dc, g_small);
    int n = g_fps.n;
    if (n < 2) {
        SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
        DrawTextW(dc, T(T_CHART_EMPTY), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        return;
    }
    double top = 35;
    for (int i = 0; i < n; i++)
        if (g_fps.fps[i] + 3 > top)
            top = g_fps.fps[i] + 3;
    top = (double)((((int)top + 9) / 10) * 10);
    int x0 = r.left + S(22), x1 = r.right - S(4), y0 = r.bottom - S(4), y1 = r.top + S(4);
    double dx = (double)(x1 - x0) / (n - 1);
#define PX(i) (x0 + (int)((i) * dx))
#define PY(v) (y0 - (int)((v) / top * (y0 - y1)))
    HBRUSH band = CreateSolidBrush(RGB(222, 236, 252));
    for (int i = 0; i < n; i++)
        if (g_fps.sel[i]) {
            RECT b = {PX(i) - (int)(dx / 2), y1, PX(i) + (int)(dx / 2) + 1, y0};
            if (b.left < x0)
                b.left = x0;
            FillRect(dc, &b, band);
        }
    DeleteObject(band);
    if (g_fps.f50_n > 1) {
        int first = -1, last = -1;
        for (int i = 0; i < n; i++)
            if (g_fps.sel[i]) {
                if (first < 0)
                    first = i;
                last = i;
            }
        if (first >= 0) {
            int bx0 = PX(first) - (int)(dx / 2), bx1 = PX(last) + (int)(dx / 2);
            if (bx0 < x0)
                bx0 = x0;
            if (bx1 > x1)
                bx1 = x1;
            if (bx1 > bx0) {
                HBRUSH dip = CreateSolidBrush(RGB(255, 196, 150));
                int col = -1;
                double lo = 0, hi = 0;
                for (int k = 0; k <= g_fps.f50_n; k++) {
                    int cx = k < g_fps.f50_n ? bx0 + (int)((double)k * (bx1 - bx0) / (g_fps.f50_n - 1)) : -2;
                    if (cx != col) {
                        if (col >= 0) {
                            double h = hi > top ? top : hi;
                            RECT c = {col, PY(h), col + 1, PY(lo) + 1};
                            FillRect(dc, &c, dip);
                        }
                        col = cx;
                        lo = hi = k < g_fps.f50_n ? g_fps.f50[k] : 0;
                    } else {
                        double v = g_fps.f50[k];
                        if (v < lo)
                            lo = v;
                        if (v > hi)
                            hi = v;
                    }
                }
                DeleteObject(dip);
            }
        }
    }
    HPEN dash = CreatePen(PS_DOT, 1, GetSysColor(COLOR_GRAYTEXT));
    HPEN old = SelectObject(dc, dash);
    SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
    for (int v = 0; v <= (int)top; v += v < 30 ? 30 : 10) {
        if (v && v != 30)
            continue;
        MoveToEx(dc, x0, PY(v), NULL);
        LineTo(dc, x1, PY(v));
        WCHAR l[8];
        wsprintfW(l, L"%d", v);
        RECT lr = {r.left + 2, PY(v) - S(7), x0 - 3, PY(v) + S(7)};
        DrawTextW(dc, l, -1, &lr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }
    HPEN line = CreatePen(PS_SOLID, S(2) > 1 ? S(2) : 2, RGB(0, 102, 204));
    SelectObject(dc, line);
    MoveToEx(dc, PX(0), PY(g_fps.fps[0]), NULL);
    for (int i = 1; i < n; i++)
        LineTo(dc, PX(i), PY(g_fps.fps[i]));
    SelectObject(dc, old);
    DeleteObject(dash);
    DeleteObject(line);
#undef PX
#undef PY
}

static int needs_vk(int a)
{
    return a == A_INSTALL || a == A_DXVK_ON;
}

static int want_dxvk(void)
{
    if (g_dxvk_arg >= 0)
        return g_dxvk_arg;
    if (g_st.dll == 1)
        return g_st.d3d9 == 1 && g_vk.result != 1 && g_vk.result != 2;
    return g_vk.result == 0;
}

static void quote_dir(WCHAR *out, int cap)
{
    lstrcpynW(out, g_dir, cap - 2);
    int n = lstrlenW(out);
    if (n && out[n - 1] == L'\\')
        lstrcatW(out, L".");
}

static int elevate(int a)
{
    WCHAR exe[MAX_PATH], params[MAX_PATH * 2 + 128], d[MAX_PATH + 2], extra[160] = L"";
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    quote_dir(d, MAX_PATH + 2);
    if (a == A_SET)
        w_fmt(extra, 160, L" /key %S /val %d", g_key, g_val);
    if (g_dxvk_arg >= 0)
        w_cat(extra, 160, g_dxvk_arg ? L" /dxvk on" : L" /dxvk off");
    w_fmt(params, MAX_PATH * 2 + 128, L"/dir \"%s\" /do %s%s /lang %s%s", d, ACTION_NAMES[a], extra,
          g_lang ? L"en" : L"ru", g_quit ? L" /quit" : L"");
    app_log(T(T_LOG_ELEVATE));
    SHELLEXECUTEINFOW sei = {sizeof sei};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.hwnd = g_quit ? NULL : g_wnd;
    sei.lpVerb = L"runas";
    sei.lpFile = exe;
    sei.lpParameters = params;
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        app_log(T(T_LOG_ELEVATE_NO));
        return 2;
    }
    DWORD code = 0;
    if (g_quit && sei.hProcess) {
        WaitForSingleObject(sei.hProcess, INFINITE);
        GetExitCodeProcess(sei.hProcess, &code);
    }
    if (sei.hProcess)
        CloseHandle(sei.hProcess);
    if (!g_quit)
        DestroyWindow(g_wnd);
    return (int)code;
}

static DWORD run_op(int a)
{
    switch (a) {
    case A_INSTALL: {
        int dx = want_dxvk();
        if (!dx && g_dxvk_arg < 0 && g_st.dll != 1)
            app_log(T(T_LOG_NODXVK));
        return op_install(g_dir, dx);
    }
    case A_UNINSTALL: return op_uninstall(g_dir);
    case A_ON: return op_set(g_dir, "Enabled", 1);
    case A_OFF: return op_set(g_dir, "Enabled", 0);
    case A_DXVK_ON: return op_dxvk(g_dir, 1);
    case A_DXVK_OFF: return op_dxvk(g_dir, 0);
    case A_DEFAULTS: return op_defaults(g_dir);
    case A_SET: return a_ieq(g_key, "#hud", 5) ? op_hud(g_dir, g_val) : op_set(g_dir, g_key, g_val);
    }
    return ERROR_INVALID_FUNCTION;
}

static int act(int a)
{
    WCHAR msg[600];
    refresh();
    if (!g_st.gamedat) {
        app_log(T(T_LOG_ERR), T(T_E_NOGAME));
        return 4;
    }
    if (g_running) {
        app_log(T(T_LOG_ERR), T(T_E_RUNNING));
        return 3;
    }
    if ((a == A_INSTALL || a == A_DXVK_ON || a == A_DEFAULTS) && !kit_files_present()) {
        app_log(T(T_LOG_ERR), T(T_E_NOFILES));
        if (!g_quit)
            MessageBoxW(g_wnd, T(T_E_NOFILES), L"RotWK Turbo", MB_OK | MB_ICONERROR);
        return 1;
    }
    if (a == A_UNINSTALL && !g_quit && MessageBoxW(g_wnd, T(T_ASK_UNINSTALL), L"RotWK Turbo",
                                                   MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
        return 2;
    if (!dir_writable(g_dir) && !g_elevated) {
        w_fmt(msg, 600, T(T_ASK_ELEVATE), g_dir);
        if (g_quit || MessageBoxW(g_wnd, msg, L"RotWK Turbo", MB_YESNO | MB_ICONQUESTION) == IDYES)
            return elevate(a);
        app_log(T(T_LOG_ELEVATE_NO));
        return 2;
    }
    HCURSOR old = SetCursor(LoadCursorW(NULL, IDC_WAIT));
    g_reported = 0;
    DWORD e = run_op(a);
    SetCursor(old);
    if (e == ERROR_ACCESS_DENIED && !g_elevated && !g_quit) {
        w_fmt(msg, 600, T(T_ASK_ELEVATE), g_dir);
        if (MessageBoxW(g_wnd, msg, L"RotWK Turbo", MB_YESNO | MB_ICONQUESTION) == IDYES)
            return elevate(a);
    }
    if (e && !g_reported) {
        WCHAR et[300];
        err_text(e, et, 300);
        app_log(T(T_LOG_ERR), et);
    }
    if (IsWindow(g_wnd))
        refresh();
    return e == ERR_RUNNING ? 3 : e == ERR_NOGAME ? 4 : e ? 1 : 0;
}

static void gpu_toggle(void)
{
    if (g_running)
        return;
    int high = g_st.gpupref != 2;
    DWORD e = gpupref_set(g_dir, high ? 2 : 0);
    if (e) {
        WCHAR et[300];
        err_text(e, et, 300);
        app_log(T(T_LOG_ERR), et);
    } else {
        app_log(T(T_LOG_GPU), T(high ? T_G_HIGH : T_G_AUTO));
    }
    refresh();
}

static int CALLBACK browse_cb(HWND h, UINT msg, LPARAM lp, LPARAM data)
{
    (void)lp;
    if (msg == BFFM_INITIALIZED && data)
        SendMessageW(h, BFFM_SETSELECTIONW, TRUE, data);
    return 0;
}

static void browse(void)
{
    WCHAR name[MAX_PATH], path[MAX_PATH], d[MAX_PATH];
    BROWSEINFOW bi = {0};
    bi.hwndOwner = g_wnd;
    bi.pszDisplayName = name;
    bi.lpszTitle = T(T_BROWSE_TITLE);
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    bi.lpfn = browse_cb;
    bi.lParam = (LPARAM)g_dir;
    PIDLIST_ABSOLUTE id = SHBrowseForFolderW(&bi);
    if (!id)
        return;
    int ok = SHGetPathFromIDListW(id, path);
    CoTaskMemFree(id);
    if (!ok || !dir_normalize(path, d))
        return;
    path_join(path, d, L"game.dat");
    if (!file_exists(path)) {
        MessageBoxW(g_wnd, T(T_GD_MISSING), L"RotWK Turbo", MB_OK | MB_ICONWARNING);
        return;
    }
    lstrcpyW(g_dir, d);
    cfg_set(L"GameDir", g_dir);
    app_log(T(T_LOG_START), TURBO_VER_WSTR, g_dir);
    refresh();
}

static void about(void)
{
    static const WCHAR CLS[] = L"RotWKTurboAbout";
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = g_inst;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = CLS;
    wc.hIcon = LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_APP));
    RegisterClassW(&wc);
    DWORD n1, n2;
    const BYTE *l1 = res_get(RES_LIC_DXVK, &n1), *l2 = res_get(RES_LIC_MH, &n2);
    int cap = 4096 + (int)(n1 + n2) * 2;
    WCHAR *text = mem_alloc(cap * sizeof(WCHAR)), *u = mem_alloc((n1 + n2 + 8) * sizeof(WCHAR));
    w_fmt(text, cap, T(T_ABOUT_TEXT), TURBO_VER_WSTR, DXVK_VERSION);
    const BYTE *lic[2] = {l1, l2};
    DWORD len[2] = {n1, n2};
    for (int k = 0; k < 2; k++) {
        if (!lic[k] || !len[k])
            continue;
        w_cat(text, cap, k ? L"\r\n\r\n=== MinHook ===\r\n" : L"=== DXVK ===\r\n");
        int m = MultiByteToWideChar(CP_UTF8, 0, (const char *)lic[k], (int)len[k], u, (int)(n1 + n2 + 4));
        u[m > 0 ? m : 0] = 0;
        int o = lstrlenW(text);
        for (int i = 0; u[i] && o < cap - 3; i++) {
            if (u[i] == L'\n' && (i == 0 || u[i - 1] != L'\r'))
                text[o++] = L'\r';
            text[o++] = u[i];
        }
        text[o] = 0;
    }
    RECT pr;
    GetWindowRect(g_wnd, &pr);
    int w = S(620), h = S(480);
    HWND win = CreateWindowExW(WS_EX_DLGMODALFRAME, CLS, T(T_ABOUT), WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                               pr.left + (pr.right - pr.left - w) / 2, pr.top + (pr.bottom - pr.top - h) / 2, w, h,
                               g_wnd, NULL, g_inst, NULL);
    RECT cr;
    GetClientRect(win, &cr);
    HWND ed = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", text,
                              WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOVSCROLL,
                              S(8), S(8), cr.right - S(16), cr.bottom - S(16), win, NULL, g_inst, NULL);
    SendMessageW(ed, WM_SETFONT, (WPARAM)g_font, TRUE);
    mem_free(text);
    mem_free(u);
}

static void finish(int code)
{
    g_exit = code;
    if (g_quit)
        DestroyWindow(g_wnd);
}

static DWORD WINAPI vk_thread(LPVOID unused)
{
    (void)unused;
    vk_run(&g_vk);
    PostMessageW(g_wnd, WM_APP_VK, 0, 0);
    return 0;
}

static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (HIWORD(wp) != BN_CLICKED)
            break;
        if (id == ID_BROWSE)
            browse();
        else if (id == ID_LANG) {
            g_lang ^= 1;
            cfg_set(L"Lang", g_lang ? L"en" : L"ru");
            apply_texts();
            refresh();
        } else if (id == ID_ABOUT)
            about();
        else if (id == ID_INSTALL)
            act(A_INSTALL);
        else if (id == ID_TOGGLE)
            act(g_st.enabled ? A_OFF : A_ON);
        else if (id == ID_UNINSTALL)
            act(A_UNINSTALL);
        else if (id == ID_DXVK)
            act(g_st.d3d9 == 1 ? A_DXVK_OFF : A_DXVK_ON);
        else if (id == ID_GPUPREF)
            gpu_toggle();
        else if (id == ID_HUD) {
            lstrcpyA(g_key, "#hud");
            g_val = IsDlgButtonChecked(h, id) != BST_CHECKED;
            act(A_SET);
        }
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        int id = GetDlgCtrlID((HWND)lp);
        if (id == ID_LOG) {
            SetBkColor(dc, GetSysColor(COLOR_WINDOW));
            return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
        }
        if (id > 0 && id < ID_MAX && g_color[id] != C_DEFAULT)
            SetTextColor(dc, g_color[id]);
        SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    }
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *di = (DRAWITEMSTRUCT *)lp;
        if (di->CtlID == ID_CHART) {
            draw_chart(di->hDC, di->rcItem);
            return TRUE;
        }
        break;
    }
    case WM_TIMER: {
        static int tick;
        WCHAR p[MAX_PATH];
        int run = g_st.gamedat && game_running(g_dir);
        path_join(p, g_dir, L"dinput8.dll");
        if (run != g_running || (g_st.gamedat && file_exists(p) != (g_st.dll != 0)))
            refresh();
        else if (run && ++tick % 4 == 0)
            last_game_text();
        return 0;
    }
    case WM_APP_VK:
        for (int i = 0; i < g_vk.n; i++) {
            WCHAR v[16], l[200];
            w_fmt(l, 200, L"%s, Vulkan %s%s", g_vk.gpu[i].name, vk_ver(g_vk.gpu[i].api, v),
                  g_vk.gpu[i].type == 4 ? L" (CPU)" : L"");
            app_log(T(T_LOG_VK), l);
        }
        if (g_vk.result < 0) {
            WCHAR l[160];
            w_fmt(l, 160, T(T_VK_FAIL), g_vk.err);
            app_log(T(T_LOG_VK), l);
        }
        refresh();
        if (g_do >= 0 && needs_vk(g_do))
            PostMessageW(h, WM_APP_DO, 0, 0);
        return 0;
    case WM_APP_DO: {
        int a = g_do;
        g_do = -1;
        if (a >= 0)
            finish(act(a));
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(g_exit);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void fonts(void)
{
    NONCLIENTMETRICSW ncm;
    memset(&ncm, 0, sizeof ncm);
    ncm.cbSize = sizeof ncm;
    if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0)) {
        ncm.cbSize = sizeof ncm - sizeof(int);
        SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, ncm.cbSize, &ncm, 0);
    }
    LOGFONTW lf = ncm.lfMessageFont;
    if (!lf.lfHeight)
        lf.lfHeight = -S(12);
    g_font = CreateFontIndirectW(&lf);
    lf.lfWeight = FW_BOLD;
    g_bold = CreateFontIndirectW(&lf);
    lf.lfWeight = FW_NORMAL;
    lf.lfHeight = lf.lfHeight * 9 / 10;
    g_small = CreateFontIndirectW(&lf);
}

static int arg_is(const WCHAR *a, const WCHAR *name)
{
    return (a[0] == L'/' || a[0] == L'-') && lstrcmpiW(a + 1, name) == 0;
}

static int app_main(int argc, LPWSTR *argv)
{
    WCHAR lang[8], logpath[MAX_PATH] = L"";
    g_inst = GetModuleHandleW(NULL);
    for (int i = 0; i < ID_MAX; i++)
        g_color[i] = C_DEFAULT;
    cfg_get(L"Lang", lang, 8);
    LANGID ui = GetUserDefaultUILanguage();
    WORD pl = PRIMARYLANGID(ui);
    g_lang = lang[0] ? lstrcmpiW(lang, L"en") == 0
                     : !(pl == LANG_RUSSIAN || pl == LANG_UKRAINIAN || pl == LANG_BELARUSIAN || pl == 0x3f);
    for (int i = 1; i < argc; i++) {
        const WCHAR *v = i + 1 < argc ? argv[i + 1] : L"";
        if (arg_is(argv[i], L"dir") && v[0])
            dir_normalize(v, g_dir), i++;
        else if (arg_is(argv[i], L"do")) {
            for (int a = 0; a < A_COUNT; a++)
                if (lstrcmpiW(v, ACTION_NAMES[a]) == 0)
                    g_do = a;
            if (lstrcmpiW(v, L"update") == 0)
                g_do = A_INSTALL;
            i++;
        } else if (arg_is(argv[i], L"dxvk")) {
            g_dxvk_arg = lstrcmpiW(v, L"on") == 0 ? 1 : lstrcmpiW(v, L"off") == 0 ? 0 : -1;
            i++;
        } else if (arg_is(argv[i], L"key")) {
            WideCharToMultiByte(CP_ACP, 0, v, -1, g_key, sizeof g_key, NULL, NULL);
            i++;
        } else if (arg_is(argv[i], L"val")) {
            char b[16];
            WideCharToMultiByte(CP_ACP, 0, v, -1, b, sizeof b, NULL, NULL);
            g_val = a_atoi(b);
            i++;
        } else if (arg_is(argv[i], L"lang")) {
            g_lang = lstrcmpiW(v, L"en") == 0;
            i++;
        } else if (arg_is(argv[i], L"log")) {
            lstrcpynW(logpath, v, MAX_PATH);
            i++;
        } else if (arg_is(argv[i], L"quit")) {
            g_quit = 1;
        }
    }
    if (g_quit && g_do < 0)
        return 2;
    if (logpath[0]) {
        g_logfile = CreateFileW(logpath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (!g_dir[0])
        find_game_dir(g_dir);

    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);
    HDC sdc = GetDC(NULL);
    g_dpi = GetDeviceCaps(sdc, LOGPIXELSY);
    ReleaseDC(NULL, sdc);
    if (g_dpi < 96)
        g_dpi = 96;
    fonts();

    WNDCLASSW wc = {0};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = g_inst;
    wc.hIcon = LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"RotWKTurbo";
    RegisterClassW(&wc);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT r = {0, 0, S(CLIENT_W), S(CLIENT_H)};
    AdjustWindowRectEx(&r, style, FALSE, 0);
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int w = r.right - r.left, h = r.bottom - r.top;
    int x = wa.left + (wa.right - wa.left - w) / 2, y = wa.top + (wa.bottom - wa.top - h) / 2;
    g_wnd = CreateWindowExW(0, wc.lpszClassName, L"RotWK Turbo", style, x > wa.left ? x : wa.left,
                            y > wa.top ? y : wa.top, w, h, NULL, NULL, g_inst, NULL);
    if (!g_wnd)
        return 1;
    create_controls();
    apply_texts();

    g_build = windows_build();
    g_wine = wine_version();
    g_ucrt = ucrt_present();
    g_elevated = is_elevated();
    g_hw_n = hw_gpus(g_hw, 8);
    g_launcher = bfme_launcher_present();
    app_log(T(T_LOG_START), TURBO_VER_WSTR, g_dir[0] ? g_dir : T(T_NODIR));
    if (g_wine)
        app_log(T(T_LOG_WINE), g_wine);
    refresh();
    if (!g_quit) {
        ShowWindow(g_wnd, SW_SHOWNORMAL);
        UpdateWindow(g_wnd);
    }
    CloseHandle(CreateThread(NULL, 0, vk_thread, NULL, 0, NULL));
    SetTimer(g_wnd, 1, 1500, NULL);
    if (g_do >= 0 && !needs_vk(g_do))
        PostMessageW(g_wnd, WM_APP_DO, 0, 0);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(g_wnd, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    if (g_logfile != INVALID_HANDLE_VALUE)
        CloseHandle(g_logfile);
    return g_exit;
}

int WINAPI wWinMainCRTStartup(void)
{
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc >= 2 && lstrcmpiW(argv[1], L"/vkcheck") == 0)
        ExitProcess((UINT)vk_check_main());
    if (argc >= 2 && lstrcmpiW(argv[1], L"/guard") == 0)
        ExitProcess((UINT)guard_main(argc >= 4 && lstrcmpiW(argv[2], L"/dir") == 0 ? argv[3] : NULL));
    ExitProcess((UINT)app_main(argc, argv));
    return 0;
}
