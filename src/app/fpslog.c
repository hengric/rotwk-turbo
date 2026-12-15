#include "app.h"

static int line_has(const char *s, int n, const char *what)
{
    return a_find(s, n, what) != NULL;
}

static int renderer_of(const char *path, int n, const WCHAR *dir, int is_dir)
{
    WCHAR w[MAX_PATH], sys[MAX_PATH];
    (void)dir;
    int m = MultiByteToWideChar(CP_ACP, 0, path, n, w, MAX_PATH - 1);
    if (m <= 0)
        return 0;
    w[m] = 0;
    while (m && (w[m - 1] == L' ' || w[m - 1] == L'\\' || w[m - 1] == L'\r'))
        w[--m] = 0;
    if (!is_dir) {
        while (m && w[m - 1] != L'\\')
            m--;
        if (m)
            w[--m] = 0;
    }
    UINT k = GetSystemWow64DirectoryW(sys, MAX_PATH);
    if (k && k < MAX_PATH && !lstrcmpiW(w, sys))
        return 1;
    k = GetSystemDirectoryW(sys, MAX_PATH);
    return k && k < MAX_PATH && !lstrcmpiW(w, sys) ? 1 : 2;
}

static float *s_f50;

static int count_lines(const char *t, DWORD n)
{
    int c = 0;
    for (DWORD i = 0; i < n; i++)
        c += t[i] == '\n';
    return c;
}

static const char *field(const char *s, const char *e, int k)
{
    for (; k > 0 && s < e; s++)
        if (*s == ',')
            k--;
    return k == 0 && s < e ? s : NULL;
}

static void sift(float *v, int root, int n)
{
    for (;;) {
        int c = 2 * root + 1;
        if (c >= n)
            return;
        if (c + 1 < n && v[c + 1] > v[c])
            c++;
        if (v[root] >= v[c])
            return;
        float t = v[root];
        v[root] = v[c];
        v[c] = t;
        root = c;
    }
}

static void sort_f(float *v, int n)
{
    for (int i = n / 2 - 1; i >= 0; i--)
        sift(v, i, n);
    for (int i = n - 1; i > 0; i--) {
        float t = v[0];
        v[0] = v[i];
        v[i] = t;
        sift(v, 0, i);
    }
}

typedef struct {
    double a, b, best_len, best_a, best_b, long_a, long_b;
    int seg, has_long;
} Segs;

static void seg_close(Segs *g)
{
    if (!g->seg)
        return;
    double len = g->b - g->a;
    if (len > g->best_len)
        g->best_len = len, g->best_a = g->a, g->best_b = g->b;
    if (len >= 60000.0)
        g->has_long = 1, g->long_a = g->a, g->long_b = g->b;
}

static int match_window(const WCHAR *dir, double *a, double *b)
{
    WCHAR p[MAX_PATH];
    DWORD n;
    path_join(p, dir, L"turbo_logic.csv");
    char *d = (char *)file_read(p, &n);
    if (!d)
        return 0;
    Segs g;
    memset(&g, 0, sizeof g);
    const char *t = d, *end = d + n;
    int prev = 0;
    while (t < end) {
        const char *e = t;
        while (e < end && *e != '\n')
            e++;
        const char *f2 = field(t, e, 2);
        if (f2 && *t >= '0' && *t <= '9') {
            double tm = a_atof(t);
            int fr = a_atoi(f2);
            if (fr >= 1) {
                if (fr < prev || prev < 1) {
                    seg_close(&g);
                    g.seg++;
                    g.a = tm;
                }
                if (fr > prev)
                    g.b = tm;
            }
            prev = fr;
        }
        t = e + 1;
    }
    seg_close(&g);
    mem_free(d);
    if (!g.seg)
        return 0;
    *a = g.has_long ? g.long_a : g.best_a;
    *b = g.has_long ? g.long_b : g.best_b;
    if (*b - *a >= 20000.0)
        *a += 5000.0, *b -= 5000.0;
    return 1;
}

static void fps50_read(const WCHAR *dir, FpsLog *fl)
{
    WCHAR p[MAX_PATH];
    DWORD n;
    mem_free(s_f50);
    s_f50 = NULL;
    path_join(p, dir, L"turbo_frames.csv");
    char *d = (char *)file_read(p, &n);
    if (!d)
        return;
    fl->f50_csv = 1;
    double a, b;
    if (!match_window(dir, &a, &b)) {
        mem_free(d);
        return;
    }
    double *st = mem_alloc((count_lines(d, n) + 1) * sizeof(double));
    int ns = 0;
    const char *t = d, *end = d + n;
    while (t < end) {
        const char *e = t;
        while (e < end && *e != '\n')
            e++;
        if (*t >= '0' && *t <= '9') {
            double tm = a_atof(t);
            if (tm >= a && tm <= b)
                st[ns++] = tm;
        }
        t = e + 1;
    }
    mem_free(d);
#define BREAK_MS 10000.0
    double span = ns >= 2 ? st[ns - 1] - st[0] : 0, breaks = 0;
    int nbreak = 0;
    for (int k = 0; k + 1 < ns; k++)
        if (st[k + 1] - st[k] >= BREAK_MS)
            breaks += st[k + 1] - st[k], nbreak++;
    if (span - breaks < 10000.0) {
        mem_free(st);
        return;
    }
    int cap = (int)((span - breaks) / 50.0) + 2, m = 0, i = 0;
    float *s = mem_alloc(cap * sizeof(float)), *sorted = mem_alloc(cap * sizeof(float));
    for (double x = st[0]; x < st[ns - 1] && m < cap; x += 50.0) {
        while (i + 1 < ns && st[i + 1] <= x)
            i++;
        double iv = st[i + 1] - st[i];
        if (iv >= BREAK_MS) {
            x = st[i + 1] - 50.0;
            continue;
        }
        s[m++] = iv > 0 ? (float)(1000.0 / iv) : 0.0f;
    }
    memcpy(sorted, s, m * sizeof(float));
    sort_f(sorted, m);
    int lt30 = 0, lt25 = 0, lt20 = 0;
    for (int k = 0; k < m; k++)
        lt30 += s[k] < 30, lt25 += s[k] < 25, lt20 += s[k] < 20;
    int worst = ns, j = 0;
    for (int k = 0; k + 1 < ns && st[k] + 1000.0 <= st[ns - 1]; k++) {
        if (st[k + 1] - st[k] >= BREAK_MS)
            continue;
        while (j < ns && st[j] < st[k] + 1000.0)
            j++;
        if (j - k < worst)
            worst = j - k;
    }
    fl->f50_fps = (ns - 1 - nbreak) * 1000.0 / (span - breaks);
    fl->f50_med = m & 1 ? sorted[m / 2] : (sorted[m / 2 - 1] + sorted[m / 2]) / 2.0;
    fl->f50_p5 = sorted[(int)(0.05 * m) < m ? (int)(0.05 * m) : m - 1];
    fl->f50_p1 = sorted[(int)(0.01 * m) < m ? (int)(0.01 * m) : m - 1];
    fl->f50_min = sorted[0];
    fl->f50_lt30 = 100.0 * lt30 / m;
    fl->f50_lt25 = 100.0 * lt25 / m;
    fl->f50_lt20 = 100.0 * lt20 / m;
    fl->f50_worst1s = worst;
    fl->f50_secs = (span - breaks) / 1000.0;
#undef BREAK_MS
    fl->f50 = s_f50 = s;
    fl->f50_n = m;
    fl->f50_have = 1;
    mem_free(sorted);
    mem_free(st);
}

void fpslog_read(const WCHAR *dir, FpsLog *fl)
{
    static int frame[FPS_MAX];
    static float logic[FPS_MAX];
    memset(fl, 0, sizeof *fl);
    fl->enabled = -1;
    fl->avg = fl->worst_min = fl->worst5 = -1;
    WCHAR p[MAX_PATH];
    path_join(p, dir, L"rotwk_turbo.log");
    WIN32_FILE_ATTRIBUTE_DATA fa;
    DWORD size;
    BYTE *d = file_read(p, &size);
    if (!d)
        return;
    fl->have = 1;
    if (GetFileAttributesExW(p, GetFileExInfoStandard, &fa))
        fl->when = fa.ftLastWriteTime;
    int has_frame = 0, fixes = 0;
    const char *t = (const char *)d, *end = t + size;
    while (t < end) {
        const char *e = t;
        while (e < end && *e != '\n')
            e++;
        int n = (int)(e - t);
        const char *s;
        if ((s = a_find(t, n, "RotWK Turbo ")) != NULL &&
            (line_has(t, n, "loaded from") || line_has(t, n, "loaded ("))) {
            s += 12;
            int k = 0;
            while (s < e && k < 23 && ((*s >= '0' && *s <= '9') || *s == '.'))
                fl->ver[k++] = (WCHAR)*s++;
            fl->ver[k] = 0;
            if (k)
                fl->enabled = !line_has(t, n, "Enabled=0");
        } else if ((s = a_find(t, n, "renderer: ")) != NULL) {
            int m = (int)(e - s - 10);
            while (m && (s[10 + m - 1] == '\r'))
                m--;
            fl->renderer = renderer_of(s + 10, m, dir, 0);
        } else if ((s = a_find(t, n, "d3d9.dll from ")) != NULL && !fl->renderer) {
            int m = (int)(e - s - 14);
            while (m && (s[14 + m - 1] == '\r'))
                m--;
            fl->renderer = renderer_of(s + 14, m, dir, 1);
        } else if ((s = a_find(t, n, " 5s: ")) != NULL) {
            if (fl->n == FPS_MAX) {
                int h = FPS_MAX / 2;
                memmove(fl->fps, fl->fps + h, h * sizeof fl->fps[0]);
                memmove(frame, frame + h, h * sizeof frame[0]);
                memmove(logic, logic + h, h * sizeof logic[0]);
                fl->n = h;
            }
            fl->fps[fl->n] = (float)a_atof(s + 5);
            const char *l = a_find(t, n, "| logic ");
            const char *avg = l ? a_find(l, (int)(e - l), " avg ") : NULL;
            logic[fl->n] = avg ? (float)a_atof(avg + 5) : 0.0f;
            const char *g = a_find(t, n, "game frame ");
            frame[fl->n] = g ? a_atoi(g + 11) : 0;
            has_frame |= g != NULL;
            fl->n++;
        } else if (line_has(t, n, "fastmutex:") || line_has(t, n, "fix lod test") || line_has(t, n, "fix limiter") ||
                   line_has(t, n, "fastmath:")) {
            fixes = 1;
        }
        t = e + 1;
    }
    mem_free(d);
    if (fl->enabled < 0 && fl->n)
        fl->enabled = fixes;

    static int game[FPS_MAX];
    int games = 0;
    for (int i = 0; i < fl->n; i++) {
        if (!has_frame) {
            games = 1;
            game[i] = logic[i] >= 0.1f ? 1 : 0;
            continue;
        }
        int f = frame[i], prev = i ? frame[i - 1] : 0;
        int fresh = f < prev || (prev == 0 && f > 0);
        if (fresh)
            games++;
        game[i] = (f > prev || (fresh && f > 0)) ? games : 0;
    }
    int best = 0, best_n = 0, last_long = 0;
    for (int g = 1; g <= games; g++) {
        int c = 0;
        for (int i = 0; i < fl->n; i++)
            c += game[i] == g;
        if (c >= 6)
            fl->matches++;
        if (c > best_n)
            best = g, best_n = c;
        if (c >= 12)
            last_long = g;
    }
    if (last_long)
        best = last_long;
    if (!best)
        return;
    static float sel[FPS_MAX];
    int k = 0;
    for (int i = 0; i < fl->n; i++)
        if (game[i] == best) {
            fl->sel[i] = 1;
            sel[k++] = fl->fps[i];
        }
    fl->sel_n = k;
    float *v = sel;
    if (k >= 4)
        v++, k -= 2;
    double sum = 0, worst5 = 1e9, worst_min = 1e9;
    for (int i = 0; i < k; i++) {
        sum += v[i];
        if (v[i] < worst5)
            worst5 = v[i];
    }
    fl->avg = sum / k;
    fl->worst5 = worst5;
    if (k >= 12) {
        double w = 0;
        for (int i = 0; i < k; i++) {
            w += v[i];
            if (i >= 12)
                w -= v[i - 12];
            if (i >= 11 && w / 12 < worst_min)
                worst_min = w / 12;
        }
        fl->worst_min = worst_min;
    }
    fps50_read(dir, fl);
}
