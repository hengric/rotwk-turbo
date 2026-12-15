#include "turbo.h"
#include "MinHook.h"
#include <string.h>
#define VA_SORT    0x005740d0u
#define VA_PARTIAL 0x00573b95u
#define THRESHOLD  16
typedef struct {
    uint32_t w[8];
} Entry;
typedef char(__cdecl *Less)(const Entry *, const Entry *);
typedef void(__cdecl *Sort_t)(Entry *, Entry *, Less);
typedef void(__cdecl *Partial_t)(Entry *, Entry *, Entry *, Less);

static Sort_t o_sort;
static DWORD g_tid;
static volatile int g_off;
static long g_sorts, g_elems, g_checked, g_mismatch, g_partial;
static Entry *g_scratch;
static size_t g_scratch_n;
static const Entry *median(const Entry *a, const Entry *b, const Entry *c, Less less)
{
    if (less(a, b)) {
        if (less(b, c))
            return b;
        return less(a, c) ? c : a;
    }
    if (less(a, c))
        return a;
    return less(b, c) ? c : b;
}
static Entry *partition(Entry *first, Entry *last, const Entry *pivot, Less less)
{
    for (;;) {
        while (less(first, pivot))
            first++;
        last--;
        while (less(pivot, last))
            last--;
        if (!(first < last))
            return first;
        Entry t = *first;
        *first = *last;
        *last = t;
        first++;
    }
}
static void intro_loop(Entry *first, Entry *last, int depth, Less less)
{
    while (last - first > THRESHOLD) {
        if (depth == 0) {
            g_partial++;
            ((Partial_t)VA_PARTIAL)(first, last, last, less);
            return;
        }
        depth--;
        Entry pivot = *median(first, first + (last - first) / 2, last - 1, less);
        Entry *cut = partition(first, last, &pivot, less);
        intro_loop(cut, last, depth, less);
        last = cut;
    }
}
static void unguarded_linear_insert(Entry *last, Entry val, Less less)
{
    Entry *next = last - 1;
    while (less(&val, next)) {
        *last = *next;
        last = next--;
    }
    *last = val;
}
static void insertion_sort(Entry *first, Entry *last, Less less)
{
    if (first == last)
        return;
    for (Entry *i = first + 1; i != last; i++) {
        Entry val = *i;
        if (less(&val, first)) {
            memmove(first + 1, first, (size_t)(i - first) * sizeof(Entry));
            *first = val;
        } else {
            unguarded_linear_insert(i, val, less);
        }
    }
}
static void fast_sort(Entry *first, Entry *last, Less less)
{
    if (first == last)
        return;
    int k = 0;
    for (int n = (int)(last - first); n != 1; n >>= 1)
        k++;
    intro_loop(first, last, 2 * k, less);
    if (last - first > THRESHOLD) {
        insertion_sort(first, first + THRESHOLD, less);
        for (Entry *i = first + THRESHOLD; i != last; i++)
            unguarded_linear_insert(i, *i, less);
    } else {
        insertion_sort(first, last, less);
    }
}
static void __cdecl hk_sort(Entry *first, Entry *last, Less less)
{
    DWORD tid = GetCurrentThreadId();
    if (!g_tid)
        g_tid = tid;
    if (g_off || tid != g_tid || last < first) {
        o_sort(first, last, less);
        return;
    }
    size_t n = (size_t)(last - first);
    g_sorts++;
    g_elems += (long)n;
    if (g_cfg.fast_sort != 2) {
        fast_sort(first, last, less);
        return;
    }
    if (n > g_scratch_n) {
        if (g_scratch)
            VirtualFree(g_scratch, 0, MEM_RELEASE);
        g_scratch_n = n + n / 2 + 64;
        g_scratch = (Entry *)VirtualAlloc(NULL, g_scratch_n * sizeof(Entry), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!g_scratch) {
            g_scratch_n = 0;
            o_sort(first, last, less);
            return;
        }
    }
    memcpy(g_scratch, first, n * sizeof(Entry));
    fast_sort(g_scratch, g_scratch + n, less);
    o_sort(first, last, less);
    g_checked++;
    if (memcmp(g_scratch, first, n * sizeof(Entry)) != 0) {
        size_t i = 0;
        while (i < n && memcmp(&g_scratch[i], &first[i], sizeof(Entry)) == 0)
            i++;
        g_mismatch++;
        g_off = 1;
        tlog("fast sort: MISMATCH in a sort of %lu (comparator %08lx), first at %lu - off", (unsigned long)n,
             (unsigned long)(uintptr_t)less, (unsigned long)i);
    }
}
int fastsort_install(void)
{
    static const uint8_t head[5] = {0x56, 0x8b, 0x74, 0x24, 0x08};
    if (memcmp((const void *)VA_SORT, head, sizeof head) != 0) {
        tlog("fast sort: unexpected code at %08lx - off", (unsigned long)VA_SORT);
        return 0;
    }
    if (!hook_create(VA_SORT, (void *)hk_sort, (void **)&o_sort))
        return 0;
    tlog("fast sort: render-list std::sort with raw moves%s", g_cfg.fast_sort == 2 ? " (verify)" : "");
    return 1;
}
void fastsort_report(void)
{
    if (!g_sorts && !g_off)
        return;
    tlog("fast sort: %ld sorts, %ld elements, %ld partial (total)", g_sorts, g_elems, g_partial);
    if (g_cfg.fast_sort == 2)
        tlog("fast sort verify: %ld checked, %ld mismatches%s", g_checked, g_mismatch, g_off ? " - off" : "");
}
