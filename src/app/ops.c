#include "app.h"
#include <shlobj.h>
const char *const SETTING_KEYS[NSET_INI] = {"DxLockFix",   "FastMutex",  "PairTable", "FastCell",  "FastMath",
                                            "ModuleCache", "RadarBatch", "Split5",    "FastCrt",   "AnimTable",
                                            "ConstDiff",   "D3dThread",  "NoMarkers", "FastSort",  "FastAabb",
                                            "FastAnim",    "FastList",   "AnimThreads", "FixLodTest", "FixExitCrash",
                                            "SmoothLimiter", "FixBatchLimit", "LogFrames", "D3dHooks"};
#define K_FASTCRT 8
#define K_D3DTHREAD 11
#define K_FIRST_NEW 12
#define K_LAST_NEW 17
#define K_FIXBATCH 21
#define NFEATURES 22
int g_reported;
static const WCHAR *const KIT_FILES[] = {L"dinput8.dll", L"d3d9.dll", L"dxvk.conf", L"rotwk_turbo.ini",
                                         L"rotwk_turbo_off.ini"};
typedef struct {
    const char *t;
    int n, pos, ls, le;
} Lines;

static int next_line(Lines *L)
{
    if (L->pos >= L->n)
        return 0;
    int e = L->ls = L->pos;
    while (e < L->n && L->t[e] != '\n')
        e++;
    L->pos = e < L->n ? e + 1 : e;
    L->le = e > L->ls && L->t[e - 1] == '\r' ? e - 1 : e;
    return 1;
}
typedef struct {
    int kind, turbo;
    const char *k, *v;
    int kn, vn;
} IniLine;
static void parse_line(const char *s, int n, IniLine *il)
{
    memset(il, 0, sizeof *il);
    int i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t'))
        i++;
    if (i == n || s[i] == ';' || s[i] == '#')
        return;
    if (s[i] == '[') {
        int a = i + 1, b = a;
        while (b < n && s[b] != ']')
            b++;
        while (a < b && s[a] == ' ')
            a++;
        while (b > a && s[b - 1] == ' ')
            b--;
        il->kind = 1;
        il->turbo = b - a == 5 && a_ieq(s + a, "turbo", 5);
        return;
    }
    int eq = i;
    while (eq < n && s[eq] != '=')
        eq++;
    if (eq == n)
        return;
    int ke = eq, vs = eq + 1, ve = n;
    while (ke > i && (s[ke - 1] == ' ' || s[ke - 1] == '\t'))
        ke--;
    while (vs < n && (s[vs] == ' ' || s[vs] == '\t'))
        vs++;
    while (ve > vs && (s[ve - 1] == ' ' || s[ve - 1] == '\t'))
        ve--;
    il->kind = 2;
    il->k = s + i;
    il->kn = ke - i;
    il->v = s + vs;
    il->vn = ve - vs;
}
static int key_is(const IniLine *il, const char *key)
{
    int n = a_len(key);
    return il->kind == 2 && il->kn == n && a_ieq(il->k, key, n);
}
static int ini_get(const char *t, int n, const char *key, char *out, int cap)
{
    Lines L = {t, n, 0, 0, 0};
    int in = 0;
    while (next_line(&L)) {
        IniLine il;
        parse_line(t + L.ls, L.le - L.ls, &il);
        if (il.kind == 1)
            in = il.turbo;
        else if (in && key_is(&il, key)) {
            int m = il.vn < cap - 1 ? il.vn : cap - 1;
            memcpy(out, il.v, m);
            out[m] = 0;
            return 1;
        }
    }
    return 0;
}
static void put_kv(Buf *o, const char *key, const char *val)
{
    buf_str(o, key);
    buf_str(o, "=");
    buf_str(o, val);
    buf_str(o, "\r\n");
}
static void ini_set(Buf *o, const char *t, int n, const char *key, const char *val)
{
    Lines L = {t, n, 0, 0, 0};
    int in = 0, done = 0, seen = 0;
    while (next_line(&L)) {
        const char *s = t + L.ls;
        int len = L.le - L.ls;
        IniLine il;
        parse_line(s, len, &il);
        if (il.kind == 1) {
            if (in && !done)
                put_kv(o, key, val), done = 1;
            in = il.turbo;
            seen |= in;
        } else if (in && key_is(&il, key)) {
            if (!done)
                put_kv(o, key, val), done = 1;
            continue;
        }
        if (L.pos >= n && len == 0)
            break;
        buf_add(o, s, len);
        buf_str(o, "\r\n");
    }
    if (!done) {
        if (!seen)
            buf_str(o, "[turbo]\r\n");
        put_kv(o, key, val);
    }
}
static void ini_merge(Buf *out, const char *tpl, int tn, const char *old, int on)
{
    Buf cur = {0};
    buf_add(&cur, tpl, tn);
    Lines L = {old, on, 0, 0, 0};
    int in = 0;
    while (next_line(&L)) {
        IniLine il;
        parse_line(old + L.ls, L.le - L.ls, &il);
        if (il.kind == 1)
            in = il.turbo;
        if (!in || il.kind != 2 || il.kn >= 64 || key_is(&il, "Enabled") || key_is(&il, "FixedSeed"))
            continue;
        char k[64];
        char *v = mem_alloc(il.vn + 1);
        memcpy(k, il.k, il.kn);
        k[il.kn] = 0;
        memcpy(v, il.v, il.vn);
        Buf nb = {0};
        ini_set(&nb, cur.p, cur.n, k, v);
        buf_free(&cur);
        cur = nb;
        mem_free(v);
    }
    *out = cur;
}
static int is_off_profile(const char *t, int n)
{
    char v[32];
    for (int i = 0; i < NFEATURES; i++)
        if (i != K_D3DTHREAD && i != K_FIXBATCH && i != K_FASTCRT &&
            !(i >= K_FIRST_NEW && i <= K_LAST_NEW) &&
            (!ini_get(t, n, SETTING_KEYS[i], v, sizeof v) || a_atoi(v) != 0))
            return 0;
    return 1;
}
static char *read_in(const WCHAR *dir, const WCHAR *name, DWORD *n)
{
    WCHAR p[MAX_PATH];
    path_join(p, dir, name);
    return (char *)file_read(p, n);
}
static void settings_file(const WCHAR *dir, WCHAR *out)
{
    WCHAR h[MAX_PATH];
    path_join(out, dir, L"rotwk_turbo.ini");
    if (!file_exists(out) && home_dir(h))
        path_join(out, h, L"rotwk_turbo.ini");
}
static char *read_settings(const WCHAR *dir, DWORD *n)
{
    WCHAR p[MAX_PATH];
    settings_file(dir, p);
    return (char *)file_read(p, n);
}
static void conf_file(const WCHAR *dir, WCHAR *out)
{
    WCHAR h[MAX_PATH], p[MAX_PATH];
    path_join(p, dir, L"d3d9.dll");
    if (file_exists(p) || !home_dir(h))
        path_join(out, dir, L"dxvk.conf");
    else
        path_join(out, h, L"dxvk\\dxvk.conf");
}
int ini_value(const WCHAR *dir, const char *key, int def)
{
    DWORD n;
    char *t = read_settings(dir, &n), v[32];
    int r = t && ini_get(t, (int)n, key, v, sizeof v) ? a_atoi(v) : def;
    mem_free(t);
    return r;
}
int ini_present(const WCHAR *dir)
{
    WCHAR p[MAX_PATH];
    settings_file(dir, p);
    return file_exists(p);
}
int ini_legacy_off(const WCHAR *dir)
{
    DWORD n;
    char *t = read_settings(dir, &n);
    int r = t && is_off_profile(t, (int)n);
    mem_free(t);
    return r;
}
static int conf_line_hud(const char *s, int n, int *commented)
{
    int i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t'))
        i++;
    *commented = i < n && s[i] == '#';
    if (*commented)
        for (i++; i < n && s[i] == ' '; i++)
            ;
    return n - i >= 8 && a_ieq(s + i, "dxvk.hud", 8);
}
int conf_hud(const WCHAR *dir)
{
    WCHAR p[MAX_PATH];
    DWORD n;
    conf_file(dir, p);
    char *t = (char *)file_read(p, &n);
    if (!t || !a_find(t, (int)n, "for RotWK")) {
        mem_free(t);
        return -1;
    }
    Lines L = {t, (int)n, 0, 0, 0};
    int on = 0, c;
    while (next_line(&L))
        if (conf_line_hud(t + L.ls, L.le - L.ls, &c) && !c)
            on = 1;
    mem_free(t);
    return on;
}
static int is_ours(const WCHAR *path, const WCHAR *name)
{
    DWORD n;
    if (lstrcmpiW(name, L"d3d9.dll") == 0) {
        const BYTE *r = res_get(RES_D3D9, &n);
        return r && file_equals(path, r, n);
    }
    if (lstrcmpiW(name, L"dinput8.dll") != 0 && lstrcmpiW(name, L"dxvk.conf") != 0)
        return 1;
    BYTE *d = file_read(path, &n);
    int r = d && a_find((const char *)d, (int)n, lstrcmpiW(name, L"dxvk.conf") == 0 ? "for RotWK" : "RotWK Turbo");
    mem_free(d);
    return r;
}
int d3d9_state(const WCHAR *dir)
{
    WCHAR p[MAX_PATH], h[MAX_PATH];
    path_join(p, dir, L"d3d9.dll");
    if (file_exists(p))
        return is_ours(p, L"d3d9.dll") ? 1 : 2;
    if (!home_dir(h) || !ini_value(dir, "Dxvk", 0))
        return 0;
    path_join(p, h, L"dxvk\\d3d9.dll");
    return file_exists(p);
}
static void backup_root(const WCHAR *dir, WCHAR *out)
{
    WCHAR h[MAX_PATH];
    if (home_dir(h) && !home_make())
        path_join(out, h, L"backup");
    else
        path_join(out, dir, L"_turbo_backup");
}
static DWORD make_backup_dir(const WCHAR *dir, const WCHAR *prefix, WCHAR *out)
{
    WCHAR root[MAX_PATH], name[64];
    backup_root(dir, root);
    if (!CreateDirectoryW(root, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        return GetLastError();
    SYSTEMTIME st;
    GetLocalTime(&st);
    for (int k = 1; k < 100; k++) {
        wsprintfW(name, k == 1 ? L"%s%04u%02u%02u-%02u%02u%02u" : L"%s%04u%02u%02u-%02u%02u%02u-%d", prefix, st.wYear,
                  st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, k);
        path_join(out, root, name);
        if (CreateDirectoryW(out, NULL))
            return 0;
        if (GetLastError() != ERROR_ALREADY_EXISTS)
            return GetLastError();
    }
    return ERROR_ALREADY_EXISTS;
}
typedef struct {
    const WCHAR *dir;
    WCHAR bdir[MAX_PATH];
    WCHAR saved[200], wrote[200];
    struct {
        const WCHAR *name;
        int existed, res;
    } j[8];
    int nj;
} Tx;
static void names_add(WCHAR *list, const WCHAR *name)
{
    if (list[0])
        w_cat(list, 200, L", ");
    w_cat(list, 200, name);
}
static DWORD tx_backup(Tx *t, const WCHAR *name)
{
    WCHAR src[MAX_PATH], dst[MAX_PATH];
    path_join(src, t->dir, name);
    if (!t->bdir[0]) {
        DWORD e = make_backup_dir(t->dir, L"", t->bdir);
        if (e) {
            t->bdir[0] = 0;
            return e;
        }
    }
    path_join(dst, t->bdir, name);
    if (!CopyFileW(src, dst, FALSE))
        return GetLastError();
    names_add(t->saved, name);
    return 0;
}
static DWORD tx_put(Tx *t, const WCHAR *name, const void *data, DWORD size)
{
    WCHAR p[MAX_PATH];
    if (!data)
        return ERROR_FILE_NOT_FOUND;
    path_join(p, t->dir, name);
    int existed = file_exists(p);
    if (existed && file_equals(p, data, size))
        return 0;
    DWORD e = existed ? tx_backup(t, name) : 0;
    if (e)
        return e;
    t->j[t->nj].name = name;
    t->j[t->nj].existed = existed;
    t->j[t->nj].res = 0;
    t->nj++;
    e = file_write(p, data, size);
    if (!e)
        names_add(t->wrote, name);
    return e;
}
static DWORD tx_del(Tx *t, const WCHAR *name, int res)
{
    WCHAR p[MAX_PATH];
    path_join(p, t->dir, name);
    if (!file_exists(p))
        return 0;
    DWORD e = res ? 0 : tx_backup(t, name);
    if (e)
        return e;
    t->j[t->nj].name = name;
    t->j[t->nj].existed = 1;
    t->j[t->nj].res = res;
    t->nj++;
    SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL);
    return DeleteFileW(p) ? 0 : GetLastError();
}
static void tx_rollback(Tx *t, DWORD err)
{
    WCHAR et[300];
    err_text(err, et, 300);
    app_log(T(T_LOG_ROLLBACK), et);
    for (int i = t->nj - 1; i >= 0; i--) {
        WCHAR p[MAX_PATH], b[MAX_PATH];
        path_join(p, t->dir, t->j[i].name);
        if (!t->j[i].existed) {
            DeleteFileW(p);
        } else if (t->j[i].res) {
            DWORD n;
            const BYTE *d = res_get(t->j[i].res, &n);
            file_write(p, d, n);
        } else {
            path_join(b, t->bdir, t->j[i].name);
            CopyFileW(b, p, FALSE);
        }
    }
    app_log(T(T_LOG_ROLLED));
    g_reported = 1;
}
static void tx_report(Tx *t)
{
    if (t->bdir[0])
        app_log(T(T_LOG_BACKUP), t->bdir, t->saved);
    else if (t->wrote[0])
        app_log(T(T_LOG_NOBACKUP));
    if (t->wrote[0])
        app_log(T(T_LOG_WROTE), t->wrote);
    if (!t->nj)
        app_log(T(T_LOG_SAME));
}
static int is_stamp(const WCHAR *s)
{
    for (int i = 0; i < 15; i++)
        if (i == 8 ? s[i] != L'-' : (s[i] < L'0' || s[i] > L'9'))
            return 0;
    return s[15] == 0 || s[15] == L'-';
}
static void restore_originals(const WCHAR *dir, int first, int count)
{
    static WCHAR names[256][24];
    static BYTE from[256];
    WCHAR roots[2][MAX_PATH], pat[MAX_PATH];
    backup_root(dir, roots[0]);
    path_join(roots[1], dir, L"_turbo_backup");
    int nn = 0;
    for (int r = 0; r < 2; r++) {
        if (r && !lstrcmpiW(roots[0], roots[1]))
            break;
        path_join(pat, roots[r], L"*");
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(pat, &fd);
        if (h == INVALID_HANDLE_VALUE)
            continue;
        do
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && is_stamp(fd.cFileName) && nn < 256 &&
                lstrlenW(fd.cFileName) < 24) {
                from[nn] = (BYTE)r;
                lstrcpyW(names[nn++], fd.cFileName);
            }
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    for (int i = 1; i < nn; i++)
        for (int k = i; k > 0 && lstrcmpW(names[k - 1], names[k]) > 0; k--) {
            WCHAR tmp[24];
            BYTE f = from[k];
            lstrcpyW(tmp, names[k]);
            lstrcpyW(names[k], names[k - 1]);
            lstrcpyW(names[k - 1], tmp);
            from[k] = from[k - 1];
            from[k - 1] = f;
        }
    for (int f = first; f < first + count; f++) {
        WCHAR dst[MAX_PATH];
        path_join(dst, dir, KIT_FILES[f]);
        if (file_exists(dst))
            continue;
        for (int i = 0; i < nn; i++) {
            WCHAR bd[MAX_PATH], src[MAX_PATH];
            path_join(bd, roots[from[i]], names[i]);
            path_join(src, bd, KIT_FILES[f]);
            if (file_exists(src) && !is_ours(src, KIT_FILES[f])) {
                if (CopyFileW(src, dst, TRUE))
                    app_log(T(T_LOG_RESTORED), KIT_FILES[f], bd);
                break;
            }
        }
    }
}
static void copy_map(void)
{
    WCHAR base[MAX_PATH], maps[MAX_PATH], dirp[MAX_PATH], file[MAX_PATH];
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, base)))
        return;
    path_join(maps, base, L"My Rise of the Witch-king Files");
    if (!dir_exists(maps))
        return;
    w_cat(maps, MAX_PATH, L"\\Maps");
    CreateDirectoryW(maps, NULL);
    path_join(dirp, maps, L"zz bench 80");
    if (dir_exists(dirp) || !CreateDirectoryW(dirp, NULL))
        return;
    path_join(file, dirp, L"zz bench 80.map");
    DWORD n;
    const BYTE *d = res_get(RES_MAP, &n);
    if (d && !file_write(file, d, n))
        app_log(T(T_LOG_MAP), maps);
}
static DWORD check_dir(const WCHAR *dir)
{
    WCHAR p[MAX_PATH];
    path_join(p, dir, L"game.dat");
    if (!dir[0] || !file_exists(p))
        return ERR_NOGAME;
    return game_running(dir) ? ERR_RUNNING : 0;
}
static DWORD home_put(const WCHAR *home, const WCHAR *rel, const void *data, DWORD size)
{
    WCHAR p[MAX_PATH];
    if (!data)
        return ERROR_FILE_NOT_FOUND;
    path_join(p, home, rel);
    return file_equals(p, data, size) ? 0 : file_write(p, data, size);
}
static DWORD home_dxvk(const WCHAR *dir, const WCHAR *home)
{
    WCHAR p[MAX_PATH];
    DWORD n, e = home_put(home, L"dxvk\\d3d9.dll", res_get(RES_D3D9, &n), n);
    path_join(p, home, L"dxvk\\dxvk.conf");
    if (e || file_exists(p))
        return e;
    char *old = read_in(dir, L"dxvk.conf", &n);
    if (old && a_find(old, (int)n, "for RotWK"))
        e = home_put(home, L"dxvk\\dxvk.conf", old, n);
    else
        e = home_put(home, L"dxvk\\dxvk.conf", res_get(RES_DXVKCONF, &n), n);
    mem_free(old);
    return e;
}
DWORD op_install(const WCHAR *dir, int dxvk)
{
    DWORD e = check_dir(dir), an = 0, bn = 0, hn = 0, tn, n;
    WCHAR home[MAX_PATH], p[MAX_PATH];
    if (e)
        return e;
    if (!ucrt_present())
        return ERR_UCRT;
    if (!home_dir(home))
        return ERROR_PATH_NOT_FOUND;
    if ((e = home_make()) != 0)
        return e;
    char *a = read_in(dir, L"rotwk_turbo.ini", &an), *b = read_in(dir, L"rotwk_turbo_off.ini", &bn);
    char *h = a ? NULL : read_in(home, L"rotwk_turbo.ini", &hn);
    const char *user = a ? a : h;
    DWORD un = a ? an : hn;
    if (a && b && is_off_profile(a, (int)an) && !is_off_profile(b, (int)bn)) {
        user = b;
        un = bn;
        app_log(T(T_LOG_SWAPPED));
    }
    const BYTE *tpl = res_get(RES_INI, &tn);
    Buf merged = {0}, on1 = {0}, ini = {0};
    if (user)
        ini_merge(&merged, (const char *)tpl, (int)tn, user, (int)un);
    else
        buf_add(&merged, tpl, (int)tn);
    ini_set(&on1, merged.p, merged.n, "Enabled", "1");
    ini_set(&ini, on1.p, on1.n, "Dxvk", dxvk ? "1" : "0");
    guard_stop();
    const BYTE *dll = res_get(RES_DINPUT8, &n);
    e = home_put(home, L"rotwk_turbo.ini", ini.p, (DWORD)ini.n);
    if (!e)
        e = home_put(home, L"dinput8.dll", dll, n);
    if (!e && dxvk)
        e = home_dxvk(dir, home);
    int moved = 0;
    if (!e) {
        Tx t;
        memset(&t, 0, sizeof t);
        t.dir = dir;
        e = tx_put(&t, L"dinput8.dll", dll, n);
        if (!e && a)
            e = tx_del(&t, L"rotwk_turbo.ini", 0), moved = 1;
        if (!e)
            e = tx_del(&t, L"rotwk_turbo_off.ini", 0);
        path_join(p, dir, L"d3d9.dll");
        if (!e && file_exists(p) && is_ours(p, L"d3d9.dll"))
            e = tx_del(&t, L"d3d9.dll", RES_D3D9), moved = 1;
        path_join(p, dir, L"dxvk.conf");
        if (!e && file_exists(p) && is_ours(p, L"dxvk.conf"))
            e = tx_del(&t, L"dxvk.conf", 0), moved = 1;
        if (e)
            tx_rollback(&t, e);
        else
            tx_report(&t);
    }
    if (!e) {
        if (moved)
            app_log(T(T_LOG_MOVED_HOME), home);
        if (wine_version()) {
            wine_override(L"dinput8", 1);
            wine_override(L"d3d9", dxvk);
            app_log(T(T_LOG_WINE_OVR), dxvk ? L"dinput8.dll, d3d9.dll" : L"dinput8.dll");
        } else if (bfme_launcher_present()) {
            DWORD g = guard_enable(dir, 1);
            if (g) {
                WCHAR et[300];
                err_text(g, et, 300);
                app_log(T(T_LOG_GUARD_ERR), et);
            } else {
                app_log(T(T_LOG_GUARD_ON));
            }
        } else if (guard_registered()) {
            guard_enable(dir, 1);
        }
        copy_map();
        app_log(T(T_LOG_INSTALLED), TURBO_VER_WSTR);
    }
    mem_free(a);
    mem_free(b);
    mem_free(h);
    buf_free(&merged);
    buf_free(&on1);
    buf_free(&ini);
    return e;
}
DWORD op_uninstall(const WCHAR *dir)
{
    DWORD e = check_dir(dir);
    if (e)
        return e;
    WCHAR rem[MAX_PATH] = L"", moved[200] = L"", home[MAX_PATH];
    int done[5], nd = 0, guarded = guard_registered() || guard_running();
    if (guarded)
        guard_enable(dir, 0);
    for (int i = 0; i < 5 && !e; i++) {
        WCHAR p[MAX_PATH], q[MAX_PATH];
        path_join(p, dir, KIT_FILES[i]);
        if (!file_exists(p) || !is_ours(p, KIT_FILES[i]))
            continue;
        if (!rem[0] && (e = make_backup_dir(dir, L"removed-", rem)) != 0)
            break;
        path_join(q, rem, KIT_FILES[i]);
        SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL);
        if (!MoveFileExW(p, q, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
            e = GetLastError();
            break;
        }
        done[nd++] = i;
        names_add(moved, KIT_FILES[i]);
    }
    if (e) {
        WCHAR et[300];
        err_text(e, et, 300);
        app_log(T(T_LOG_ROLLBACK), et);
        while (nd--) {
            WCHAR p[MAX_PATH], q[MAX_PATH];
            path_join(p, dir, KIT_FILES[done[nd]]);
            path_join(q, rem, KIT_FILES[done[nd]]);
            MoveFileExW(q, p, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED);
        }
        app_log(T(T_LOG_ROLLED));
        if (guarded)
            guard_enable(dir, 1);
        g_reported = 1;
        return e;
    }
    if (nd)
        app_log(T(T_LOG_MOVED), rem, moved);
    else
        app_log(T(T_LOG_NOTHING));
    restore_originals(dir, 0, 3);
    if (home_dir(home)) {
        static const WCHAR *const GONE[] = {L"dinput8.dll", L"dxvk\\d3d9.dll", L"RotWK_Turbo.exe"};
        for (int i = 0; i < 3; i++) {
            WCHAR p[MAX_PATH];
            path_join(p, home, GONE[i]);
            DeleteFileW(p);
        }
    }
    if (guarded)
        app_log(T(T_LOG_GUARD_OFF));
    if (wine_version()) {
        wine_override(L"dinput8", 0);
        wine_override(L"d3d9", 0);
    }
    app_log(T(T_LOG_UNINSTALLED));
    return 0;
}
static DWORD write_ini(const WCHAR *dir, Buf *o)
{
    WCHAR p[MAX_PATH];
    settings_file(dir, p);
    return file_write(p, o->p, (DWORD)o->n);
}
DWORD op_dxvk(const WCHAR *dir, int on)
{
    DWORD e = check_dir(dir), n;
    WCHAR home[MAX_PATH], p[MAX_PATH];
    if (e)
        return e;
    if (!home_dir(home))
        return ERROR_PATH_NOT_FOUND;
    if ((e = home_make()) != 0 || (on && (e = home_dxvk(dir, home)) != 0))
        return e;
    char *t0 = read_settings(dir, &n);
    if (!t0)
        return ERR_NOTINST;
    Buf o = {0};
    ini_set(&o, t0, (int)n, "Dxvk", on ? "1" : "0");
    mem_free(t0);
    Tx t;
    memset(&t, 0, sizeof t);
    t.dir = dir;
    path_join(p, dir, L"d3d9.dll");
    if (file_exists(p))
        e = tx_del(&t, L"d3d9.dll", is_ours(p, L"d3d9.dll") ? RES_D3D9 : 0);
    if (!e)
        e = write_ini(dir, &o);
    buf_free(&o);
    if (e) {
        tx_rollback(&t, e);
        return e;
    }
    if (t.nj)
        tx_report(&t);
    if (!on)
        restore_originals(dir, 1, 1);
    if (wine_version())
        wine_override(L"d3d9", on);
    app_log(T(on ? T_LOG_DXVK_ON : T_LOG_DXVK_OFF));
    return 0;
}
DWORD op_set(const WCHAR *dir, const char *key, int val)
{
    DWORD e = check_dir(dir), n;
    if (e)
        return e;
    char *t = read_settings(dir, &n), v[16];
    if (!t)
        return ERR_NOTINST;
    wsprintfA(v, "%d", val);
    Buf o = {0};
    ini_set(&o, t, (int)n, key, v);
    e = write_ini(dir, &o);
    mem_free(t);
    buf_free(&o);
    if (!e) {
        if (a_ieq(key, "Enabled", 8))
            app_log(T(val ? T_LOG_ON : T_LOG_OFF));
        else
            app_log(T(T_LOG_SET), key, val);
    }
    return e;
}

DWORD op_defaults(const WCHAR *dir)
{
    DWORD e = check_dir(dir), tn;
    if (e)
        return e;
    if (!ini_present(dir))
        return ERR_NOTINST;
    int en = ini_value(dir, "Enabled", 1), dx = ini_value(dir, "Dxvk", 0);
    const BYTE *tpl = res_get(RES_INI, &tn);
    if (!tpl)
        return ERROR_FILE_NOT_FOUND;
    Buf o1 = {0}, o = {0};
    ini_set(&o1, (const char *)tpl, (int)tn, "Enabled", en ? "1" : "0");
    ini_set(&o, o1.p, o1.n, "Dxvk", dx ? "1" : "0");
    e = write_ini(dir, &o);
    buf_free(&o1);
    buf_free(&o);
    if (!e && conf_hud(dir) > 0)
        e = op_hud(dir, 0);
    if (!e)
        app_log(T(T_LOG_DEFAULTS));
    return e;
}
DWORD op_hud(const WCHAR *dir, int on)
{
    DWORD e = check_dir(dir), n;
    if (e)
        return e;
    WCHAR p[MAX_PATH];
    conf_file(dir, p);
    char *t = (char *)file_read(p, &n);
    if (!t || !a_find(t, (int)n, "for RotWK")) {
        mem_free(t);
        return ERR_NOTINST;
    }
    const char *eol = a_find(t, (int)n, "\r\n") ? "\r\n" : "\n";
    const char *line = on ? "dxvk.hud = fps,frametimes" : "# dxvk.hud = fps,frametimes";
    Buf o = {0};
    Lines L = {t, (int)n, 0, 0, 0};
    int done = 0, c;
    while (next_line(&L)) {
        const char *s = t + L.ls;
        int len = L.le - L.ls;
        if (L.pos >= (int)n && len == 0)
            break;
        if (conf_line_hud(s, len, &c)) {
            if (!done)
                buf_str(&o, line), buf_str(&o, eol), done = 1;
            continue;
        }
        buf_add(&o, s, len);
        buf_str(&o, eol);
    }
    if (!done)
        buf_str(&o, line), buf_str(&o, eol);
    e = file_write(p, o.p, (DWORD)o.n);
    mem_free(t);
    buf_free(&o);
    if (!e)
        app_log(T(T_LOG_HUD), T(on ? T_ON : T_OFF));
    return e;
}
