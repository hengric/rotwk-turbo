#include "turbo.h"
#include "MinHook.h"
#define VA_COLLISION_SUBSYS 0x00de4360u
#define VA_PAIR_ADD         0x00b6d730u
#define VA_PAIR_REMOVE      0x00b6d3b0u
#define VA_PAIR_CLEAR       0x00b6cc30u
#define VA_PAIR_FREEALL     0x00b6d1b0u
#define VA_PAIR_UNLINK      0x00b6cce0u
#define VA_DROP_PROXY       0x00b6d4a0u
#define VA_OVL_ADD          0x00b6d5e0u
#define VA_OVL_REMOVE       0x00b6d2b0u
#define VA_ALLOC            0x0042f6e0u
#define VA_FREE             0x0042f6a0u
#define PAIR_BUCKETS        11131
#define OVERLAP_BUCKETS     1171
#define OFS_PAIRS           0x18
#define OFS_FREE            0xae04
#define OFS_CURSOR          0xae0c
#define OFS_OVERLAPS        0xae10
#define OFS_AXES            0xc068
#define OFS_PROXY_PAIRS     0x20
#define OFS_PROXY_ID        0x9c
#define OFS_PROXY_GROUP     0xa0
#define NEW_BITS            18
static uint32_t g_bits = NEW_BITS;
#define SLOT_BITS0          16
typedef struct Pair Pair;
struct Pair {
    uint8_t *a, *b;
    uint32_t ida, idb;
    int count;
    void **a_pprev;
    void **a_next;
    Pair *a_self;
    void **b_pprev;
    void **b_next;
    Pair *b_self;
    Pair **pprev;
    Pair *next;
};
typedef struct {
    uint32_t ida, idb;
    Pair *rec;
    uint32_t count;
} Slot;
typedef void(THISCALL *OvlFn)(uint8_t *ovl, const Pair *key);
typedef void(THISCALL *UnlinkFn)(uint8_t *tbl, Pair *p);
typedef struct {
    uint8_t *sap;
    Pair **buckets;
    Slot *slots;
    uint32_t bits, used, grow_at;
} Table;
static Table g_tables[4];
static Table *g_last;
static int g_mode;
static long g_pair_calls;
static Pair *g_nochain;
static volatile unsigned long g_peak, g_grows, g_checks, g_bad;
static volatile double g_grow_ms;
static Table *table_find(uint8_t *sap)
{
    if (g_last && g_last->sap == sap)
        return g_last;
    for (int i = 0; i < 4; i++)
        if (g_tables[i].sap == sap)
            return g_last = &g_tables[i];
    return NULL;
}
static int slots_resize(Table *t, uint32_t bits);
static Table *table_get(uint8_t *sap)
{
    Table *t = table_find(sap);
    if (t)
        return t;
    for (int i = 0; i < 4; i++)
        if (!g_tables[i].sap) {
            t = &g_tables[i];
            if (g_mode != 1) {
                t->buckets = (Pair **)VirtualAlloc(NULL, sizeof(Pair *) << g_bits, MEM_COMMIT | MEM_RESERVE,
                                                   PAGE_READWRITE);
                if (!t->buckets)
                    break;
            }
            if (g_mode && !slots_resize(t, SLOT_BITS0)) {
                if (t->buckets)
                    VirtualFree(t->buckets, 0, MEM_RELEASE);
                t->buckets = NULL;
                break;
            }
            t->sap = sap;
            if (g_mode)
                tlog("pair slots: %u slots for SAP %p%s", 1u << t->bits, (void *)sap,
                     g_mode == 2 ? " (checked against the chains)" : "");
            else
                tlog("pair table: %u buckets for SAP %p", 1u << g_bits, (void *)sap);
            return g_last = t;
        }
    tlog("pair table: no slot for SAP %p", (void *)sap);
    ExitProcess(0xdead);
}
static inline Pair **bucket(Table *t, uint32_t ida, uint32_t idb)
{
    uint32_t key = (ida << 16) + idb;
    return &t->buckets[(key * 0x9E3779B1u) >> (32 - g_bits)];
}
static inline int pair_key(uint8_t **p1, uint8_t **p2)
{
    int grp = *(int *)(*p1 + OFS_PROXY_GROUP);
    if (grp && grp == *(int *)(*p2 + OFS_PROXY_GROUP))
        return 0;
    if (*(uint32_t *)(*p2 + OFS_PROXY_ID) < *(uint32_t *)(*p1 + OFS_PROXY_ID)) {
        uint8_t *t = *p1;
        *p1 = *p2;
        *p2 = t;
    }
    return 1;
}
static void defer_log(uint8_t *sap, uint8_t *a, uint8_t *b, uint32_t ida, uint32_t idb, int remove);
static void defer_flush(void);
static uint32_t g_ndops;
static uint8_t *g_dsap;
static int g_defer_on;
static void pair_add(uint8_t *sap, Table *t, uint8_t *p1, uint8_t *p2, uint32_t ida, uint32_t idb)
{
    Pair **slot = bucket(t, ida, idb);
    for (Pair *e = *slot; e; e = e->next)
        if (e->ida == ida && e->idb == idb) {
            if (++e->count == *(int *)(sap + OFS_AXES)) {
                Pair key = {p1, p2, ida, idb, 0, 0, 0, 0, 0, 0, 0, 0, 0};
                ((OvlFn)VA_OVL_ADD)(sap + OFS_OVERLAPS, &key);
            }
            return;
        }
    Pair *e = *(Pair **)(sap + OFS_FREE);
    if (e)
        *(Pair **)(sap + OFS_FREE) = e->next;
    else
        e = ((Pair * (*)(size_t)) VA_ALLOC)(sizeof(Pair));
    e->a = p1;
    e->b = p2;
    e->ida = ida;
    e->idb = idb;
    e->count = 1;
    e->pprev = slot;
    e->next = *slot;
    if (e->next)
        e->next->pprev = &e->next;
    *slot = e;
    void **head = (void **)(p1 + OFS_PROXY_PAIRS);
    e->a_pprev = head;
    e->a_next = (void **)*head;
    if (e->a_next)
        *e->a_next = &e->a_next;
    *head = &e->a_pprev;
    head = (void **)(p2 + OFS_PROXY_PAIRS);
    e->b_pprev = head;
    e->b_next = (void **)*head;
    if (e->b_next)
        *e->b_next = &e->b_next;
    *head = &e->b_pprev;
    e->b_self = e;
    e->a_self = e;
}
static void THISCALL hk_add(uint8_t *sap, uint8_t *p1, uint8_t *p2)
{
    g_pair_calls++;
    if (!pair_key(&p1, &p2))
        return;
    uint32_t ida = *(uint32_t *)(p1 + OFS_PROXY_ID), idb = *(uint32_t *)(p2 + OFS_PROXY_ID);
    if (g_defer_on)
        defer_log(sap, p1, p2, ida, idb, 0);
    else
        pair_add(sap, table_get(sap), p1, p2, ida, idb);
}
static void pair_remove(uint8_t *sap, Table *t, uint32_t ida, uint32_t idb)
{
    Pair *e = *bucket(t, ida, idb);
    while (e && (e->ida != ida || e->idb != idb))
        e = e->next;
    if (!e)
        return;
    if (e->count == *(int *)(sap + OFS_AXES)) {
        Pair key = {0, 0, ida, idb, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        ((OvlFn)VA_OVL_REMOVE)(sap + OFS_OVERLAPS, &key);
    }
    if (--e->count)
        return;
    if (e->a_next)
        *e->a_next = e->a_pprev;
    *e->a_pprev = e->a_next;
    e->a_pprev = NULL;
    if (e->b_next)
        *e->b_next = e->b_pprev;
    *e->b_pprev = e->b_next;
    e->b_pprev = NULL;
    ((UnlinkFn)VA_PAIR_UNLINK)(sap + OFS_PAIRS, e);
}
static void THISCALL hk_remove(uint8_t *sap, uint8_t *p1, uint8_t *p2)
{
    g_pair_calls++;
    if (!pair_key(&p1, &p2))
        return;
    uint32_t ida = *(uint32_t *)(p1 + OFS_PROXY_ID), idb = *(uint32_t *)(p2 + OFS_PROXY_ID);
    if (g_defer_on)
        defer_log(sap, p1, p2, ida, idb, 1);
    else
        pair_remove(sap, table_get(sap), ida, idb);
}
#define VA_SAP_UPDATE       0x00b6d8a0u
#define DEFER_MAX           4096
#define DEFER_BUCKET        16
#define DEFER_HEAD          8
#define DEFER_LINKS         4
typedef struct {
    uintptr_t a;
    uint8_t *b;
    uint32_t ida, idb;
} DeferOp;
static DeferOp g_dops[DEFER_MAX];
static volatile unsigned long g_dcalls, g_dflushes, g_dflush_drop;
static void(THISCALL *orig_sapupd)(uint8_t *sap);
static void(THISCALL *orig_drop)(uint8_t *sap, uint8_t *proxy);
static void defer_flush(void)
{
    uint32_t n = g_ndops;
    if (!n)
        return;
    g_ndops = 0;
    uint8_t *sap = g_dsap;
    Table *t = table_get(sap);
    const DeferOp *op = g_dops;
    for (uint32_t i = 0; i < n && i < DEFER_BUCKET; i++)
        __builtin_prefetch(bucket(t, op[i].ida, op[i].idb));
    for (uint32_t i = 0; i < n; i++) {
        if (i + DEFER_BUCKET < n)
            __builtin_prefetch(bucket(t, op[i + DEFER_BUCKET].ida, op[i + DEFER_BUCKET].idb));
        if (i + DEFER_HEAD < n) {
            const Pair *h = *bucket(t, op[i + DEFER_HEAD].ida, op[i + DEFER_HEAD].idb);
            if (h) {
                __builtin_prefetch(h);
                __builtin_prefetch((const uint8_t *)h + 0x33);
            }
        }
        if (i + DEFER_LINKS < n) {
            const DeferOp *f = &op[i + DEFER_LINKS];
            if (f->a & 1) {
                const Pair *e = *bucket(t, f->ida, f->idb);
                while (e && (e->ida != f->ida || e->idb != f->idb))
                    e = e->next;
                if (e) {
                    __builtin_prefetch(e->a_next);
                    __builtin_prefetch(e->a_pprev);
                    __builtin_prefetch(e->b_next);
                    __builtin_prefetch(e->b_pprev);
                }
            } else {
                __builtin_prefetch(*(void **)((uint8_t *)f->a + OFS_PROXY_PAIRS));
                __builtin_prefetch(*(void **)(f->b + OFS_PROXY_PAIRS));
            }
        }
        if (op[i].a & 1)
            pair_remove(sap, t, op[i].ida, op[i].idb);
        else
            pair_add(sap, t, (uint8_t *)op[i].a, op[i].b, op[i].ida, op[i].idb);
    }
    g_dflushes++;
}
static void defer_log(uint8_t *sap, uint8_t *a, uint8_t *b, uint32_t ida, uint32_t idb, int remove)
{
    if (sap != g_dsap) {
        defer_flush();
        g_dsap = sap;
    }
    DeferOp *o = &g_dops[g_ndops++];
    o->a = (uintptr_t)a | (uintptr_t)remove;
    o->b = b;
    o->ida = ida;
    o->idb = idb;
    g_dcalls++;
    if (g_ndops == DEFER_MAX)
        defer_flush();
}
static void THISCALL hk_sapupd(uint8_t *sap)
{
    g_defer_on = 1;
    orig_sapupd(sap);
    defer_flush();
    g_defer_on = 0;
}
static void THISCALL hk_drop_defer(uint8_t *sap, uint8_t *proxy)
{
    if (g_ndops)
        g_dflush_drop++;
    defer_flush();
    orig_drop(sap, proxy);
}
int pair_defer_install(void)
{
    if (g_mode != 0)
        return 0;
    if (!hook_create(VA_DROP_PROXY, (void *)hk_drop_defer, (void **)&orig_drop))
        return 0;
    if (!hook_create(VA_SAP_UPDATE, (void *)hk_sapupd, (void **)&orig_sapupd)) {
        MH_RemoveHook((LPVOID)VA_DROP_PROXY);
        return 0;
    }
    return 1;
}
void pair_defer_report(void)
{
    tlog("pair defer: %lu calls replayed in %lu batches (%lu before a drop) (total)", g_dcalls, g_dflushes,
         g_dflush_drop);
}
static inline uint32_t slot_mask(const Table *t)
{
    return (1u << t->bits) - 1;
}
static inline uint32_t slot_home(const Table *t, uint32_t ida, uint32_t idb)
{
    uint32_t h = ((ida * 0x9E3779B1u) ^ idb) * 0x85EBCA77u;
    return (h >> (32 - t->bits)) & ~3u;
}
static inline Slot *slot_probe(const Table *t, uint32_t ida, uint32_t idb)
{
    uint32_t mask = slot_mask(t), i = slot_home(t, ida, idb);
    for (;;) {
        Slot *s = &t->slots[i];
        if (!s->rec || (s->ida == ida && s->idb == idb))
            return s;
        i = (i + 1) & mask;
    }
}
static void slot_delete(Table *t, Slot *s)
{
    uint32_t mask = slot_mask(t), i = (uint32_t)(s - t->slots), j = i;
    for (;;) {
        j = (j + 1) & mask;
        Slot *n = &t->slots[j];
        if (!n->rec)
            break;
        uint32_t h = slot_home(t, n->ida, n->idb);
        if (((j - h) & mask) >= ((j - i) & mask)) {
            t->slots[i] = *n;
            i = j;
        }
    }
    t->slots[i].rec = NULL;
    t->used--;
}
static int slots_resize(Table *t, uint32_t bits)
{
    uint64_t t0 = qpc();
    Slot *ns = (Slot *)VirtualAlloc(NULL, sizeof(Slot) << bits, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!ns)
        return 0;
    Slot *old = t->slots;
    uint32_t n_old = old ? 1u << t->bits : 0;
    t->slots = ns;
    t->bits = bits;
    t->grow_at = (5u << bits) >> 3;
    for (uint32_t i = 0; i < n_old; i++)
        if (old[i].rec)
            *slot_probe(t, old[i].ida, old[i].idb) = old[i];
    if (old) {
        VirtualFree(old, 0, MEM_RELEASE);
        g_grows++;
        g_grow_ms = (double)(qpc() - t0) * g_qpc_ms;
    }
    return 1;
}
static void slots_grow(Table *t)
{
    if (t->bits < 26 && slots_resize(t, t->bits + 1))
        return;
    uint32_t n = 1u << t->bits;
    if (t->grow_at < n - n / 16) {
        tlog("pair slots: no memory for %u slots - %u of %u used", n * 2, t->used, n);
        t->grow_at = n - n / 16;
        return;
    }
    tlog("pair slots: table full (%u of %u)", t->used, n);
    ExitProcess(0xdead);
}
static void slot_check(Table *t, uint32_t ida, uint32_t idb, const Slot *s, const char *op)
{
    Pair *c = *bucket(t, ida, idb);
    while (c && (c->ida != ida || c->idb != idb))
        c = c->next;
    g_checks++;
    if (c == s->rec && (!c || (uint32_t)c->count == s->count))
        return;
    if (g_bad++ < 8)
        tlog("pair slots: MISMATCH %s %lu/%lu: slot %p count %lu, chain %p count %d", op, (unsigned long)ida,
             (unsigned long)idb, (void *)s->rec, (unsigned long)s->count, (void *)c, c ? c->count : 0);
}
static inline void pair_release(uint8_t *sap, Pair *e)
{
    if (*(Pair **)(sap + OFS_CURSOR) == e)
        *(Pair **)(sap + OFS_CURSOR) = e->next;
    if (g_mode == 2) {
        if (e->next)
            e->next->pprev = e->pprev;
        *e->pprev = e->next;
    }
    e->pprev = NULL;
    e->next = *(Pair **)(sap + OFS_FREE);
    *(Pair **)(sap + OFS_FREE) = e;
}
static void THISCALL hk_add_s(uint8_t *sap, uint8_t *p1, uint8_t *p2)
{
    g_pair_calls++;
    if (!pair_key(&p1, &p2))
        return;
    uint32_t ida = *(uint32_t *)(p1 + OFS_PROXY_ID), idb = *(uint32_t *)(p2 + OFS_PROXY_ID);
    Table *t = table_get(sap);
    Slot *s = slot_probe(t, ida, idb);
    if (g_mode == 2)
        slot_check(t, ida, idb, s, "add");
    Pair *e = s->rec;
    if (e) {
        int c = (int)++s->count;
        e->count = c;
        if (c == *(int *)(sap + OFS_AXES)) {
            Pair key = {p1, p2, ida, idb, 0, 0, 0, 0, 0, 0, 0, 0, 0};
            ((OvlFn)VA_OVL_ADD)(sap + OFS_OVERLAPS, &key);
        }
        return;
    }
    if (t->used >= t->grow_at) {
        slots_grow(t);
        s = slot_probe(t, ida, idb);
    }
    e = *(Pair **)(sap + OFS_FREE);
    if (e)
        *(Pair **)(sap + OFS_FREE) = e->next;
    else
        e = ((Pair * (*)(size_t)) VA_ALLOC)(sizeof(Pair));
    e->a = p1;
    e->b = p2;
    e->ida = ida;
    e->idb = idb;
    e->count = 1;
    if (g_mode == 2) {
        Pair **slot = bucket(t, ida, idb);
        e->pprev = slot;
        e->next = *slot;
        if (e->next)
            e->next->pprev = &e->next;
        *slot = e;
    } else {
        e->pprev = &g_nochain;
        e->next = NULL;
    }
    void **head = (void **)(p1 + OFS_PROXY_PAIRS);
    e->a_pprev = head;
    e->a_next = (void **)*head;
    if (e->a_next)
        *e->a_next = &e->a_next;
    *head = &e->a_pprev;
    head = (void **)(p2 + OFS_PROXY_PAIRS);
    e->b_pprev = head;
    e->b_next = (void **)*head;
    if (e->b_next)
        *e->b_next = &e->b_next;
    *head = &e->b_pprev;
    e->b_self = e;
    e->a_self = e;
    s->ida = ida;
    s->idb = idb;
    s->rec = e;
    s->count = 1;
    if (++t->used > g_peak)
        g_peak = t->used;
}
static void THISCALL hk_remove_s(uint8_t *sap, uint8_t *p1, uint8_t *p2)
{
    g_pair_calls++;
    if (!pair_key(&p1, &p2))
        return;
    uint32_t ida = *(uint32_t *)(p1 + OFS_PROXY_ID), idb = *(uint32_t *)(p2 + OFS_PROXY_ID);
    Table *t = table_get(sap);
    Slot *s = slot_probe(t, ida, idb);
    if (g_mode == 2)
        slot_check(t, ida, idb, s, "remove");
    Pair *e = s->rec;
    if (!e)
        return;
    int c = (int)s->count;
    if (c == *(int *)(sap + OFS_AXES)) {
        Pair key = {0, 0, ida, idb, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        ((OvlFn)VA_OVL_REMOVE)(sap + OFS_OVERLAPS, &key);
    }
    s->count = (uint32_t)--c;
    e->count = c;
    if (c)
        return;
    if (e->a_next)
        *e->a_next = e->a_pprev;
    *e->a_pprev = e->a_next;
    e->a_pprev = NULL;
    if (e->b_next)
        *e->b_next = e->b_pprev;
    *e->b_pprev = e->b_next;
    e->b_pprev = NULL;
    pair_release(sap, e);
    slot_delete(t, s);
}
static void THISCALL hk_drop_s(uint8_t *sap, uint8_t *proxy)
{
    Table *t = table_find(sap);
    void **head = (void **)(proxy + OFS_PROXY_PAIRS);
    while (*head) {
        Pair *e = (Pair *)((void **)*head)[2];
        if (e->a_next)
            *e->a_next = e->a_pprev;
        *e->a_pprev = e->a_next;
        e->a_pprev = NULL;
        if (e->b_next)
            *e->b_next = e->b_pprev;
        *e->b_pprev = e->b_next;
        e->b_pprev = NULL;
        uint32_t ida = e->ida, idb = e->idb;
        Pair key = {0, 0, ida, idb, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        ((OvlFn)VA_OVL_REMOVE)(sap + OFS_OVERLAPS, &key);
        pair_release(sap, e);
        Slot *s = t ? slot_probe(t, ida, idb) : NULL;
        if (s && s->rec == e)
            slot_delete(t, s);
        else if (g_bad++ < 8)
            tlog("pair slots: MISMATCH drop %lu/%lu: record %p, slot %p", (unsigned long)ida, (unsigned long)idb,
                 (void *)e, s ? (void *)s->rec : NULL);
    }
}
static void clear_buckets(uint8_t *sap, Pair **b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        for (Pair *e = b[i], *next; e; e = next) {
            next = e->next;
            e->next = *(Pair **)(sap + OFS_FREE);
            *(Pair **)(sap + OFS_FREE) = e;
        }
        b[i] = NULL;
    }
}
static void free_buckets(Pair **b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        for (Pair *e = b[i], *next; e; e = next) {
            next = e->next;
            ((void (*)(void *))VA_FREE)(e);
        }
}
static void THISCALL hk_clear(uint8_t *tbl)
{
    uint8_t *sap = tbl - OFS_PAIRS;
    if (g_ndops)
        defer_flush();
    Table *t = table_find(sap);
    if (t && t->buckets)
        clear_buckets(sap, t->buckets, 1u << g_bits);
    if (t && t->slots) {
        for (uint32_t i = 0, n = 1u << t->bits; i < n; i++) {
            Pair *e = t->slots[i].rec;
            if (!e)
                continue;
            if (!t->buckets) {
                e->next = *(Pair **)(sap + OFS_FREE);
                *(Pair **)(sap + OFS_FREE) = e;
            }
            t->slots[i].rec = NULL;
        }
        t->used = 0;
    }
    clear_buckets(sap, (Pair **)tbl, PAIR_BUCKETS);
}
static void THISCALL hk_freeall(uint8_t *tbl)
{
    uint8_t *sap = tbl - OFS_PAIRS;
    if (g_ndops && g_dsap == sap) {
        tlog("pair defer: %lu calls left at free-all - dropped", (unsigned long)g_ndops);
        g_ndops = 0;
    }
    Table *t = table_find(sap);
    if (t) {
        if (t->buckets) {
            free_buckets(t->buckets, 1u << g_bits);
            VirtualFree(t->buckets, 0, MEM_RELEASE);
        } else if (t->slots) {
            for (uint32_t i = 0, n = 1u << t->bits; i < n; i++)
                if (t->slots[i].rec)
                    ((void (*)(void *))VA_FREE)(t->slots[i].rec);
        }
        if (t->slots)
            VirtualFree(t->slots, 0, MEM_RELEASE);
        memset(t, 0, sizeof *t);
        g_last = NULL;
    }
    free_buckets((Pair **)tbl, PAIR_BUCKETS);
    for (Pair *e = *(Pair **)(sap + OFS_FREE), *next; e; e = next) {
        next = e->next;
        ((void (*)(void *))VA_FREE)(e);
    }
}
int collision_install(int slots, int bits)
{
    g_bits = bits >= 14 && bits <= 22 ? (uint32_t)bits : NEW_BITS;
    static const uintptr_t target[5] = {VA_DROP_PROXY, VA_PAIR_ADD, VA_PAIR_REMOVE, VA_PAIR_CLEAR, VA_PAIR_FREEALL};
    int mode = slots < 0 ? 0 : slots > 2 ? 2 : slots, first = mode ? 0 : 1;
    void *detour[5] = {(void *)hk_drop_s, mode ? (void *)hk_add_s : (void *)hk_add,
                       mode ? (void *)hk_remove_s : (void *)hk_remove, (void *)hk_clear, (void *)hk_freeall};
    void *unused;
    for (int i = first; i < 5; i++)
        if (!hook_create(target[i], detour[i], &unused)) {
            while (--i >= first)
                MH_RemoveHook((LPVOID)target[i]);
            return -1;
        }
    g_mode = mode;
    return mode;
}
#define VA_OVL_PREPASS      0x00b6cf90u
#define VA_OVL_WALK         0x00b6d060u
#define OFS_OVL_FREE        0xc05c
#define OFS_OVL_IDX         0xc060
#define OFS_OVL_CUR         0xc064
#define ORD_MAX             65536
#define OVL_LANES           16
#define OWNER(proxy)        (*(void **)((uint8_t *)(proxy) + 4))
#define MOVED(proxy)        (*(int *)((uint8_t *)(proxy) + 0x10))
typedef void *(THISCALL *OvlObjFn)(void *owner);
typedef uint8_t(THISCALL *OvlTestFn)(void *owner, void *other, void *p, void *q);
typedef void(THISCALL *OvlHitFn)(void *owner, void *other, void *p, void *q);
typedef uint8_t(THISCALL *ObjTestFn)(void *obj, void *other);
#define VA_OBJ_GETOBJ       0x0069a6f4u
#define VA_OBJ_TEST         0x0068c7b2u
#define VA_OBJ_TEST_IMPL    0x0068ba2au
static int g_obj_fast;
static inline void *ovl_object(void *owner)
{
    void **vt = *(void ***)owner;
    if (g_obj_fast && vt[3] == (void *)VA_OBJ_GETOBJ)
        return (uint8_t *)owner - 0x70;
    return ((OvlObjFn)vt[3])(owner);
}
static inline uint8_t ovl_test(void *owner, void **vt, void *other, void *p, void *q)
{
    if (g_obj_fast && vt[8] == (void *)VA_OBJ_TEST)
        return ((ObjTestFn)VA_OBJ_TEST_IMPL)((uint8_t *)owner - 0x70, other);
    return ((OvlTestFn)vt[8])(owner, other, p, q);
}
static inline void ovl_hit(void *owner, void **vt, void *other, void *p, void *q)
{
    if (g_cfg.collide_memo && vt[9] == (void *)VA_OBJ_ONCOLLIDE)
        collide_obj(owner, other, p, q);
    else
        ((OvlHitFn)vt[9])(owner, other, p, q);
}
static Pair *g_ord[ORD_MAX];
static uint32_t g_nord;
static volatile unsigned long g_walks, g_walk_recs, g_walk_lost;
static void ovl_collect(Pair **bk)
{
    uint32_t n = 0;
    for (uint32_t b0 = 0; b0 < OVERLAP_BUCKETS; b0 += OVL_LANES) {
        uint32_t m = OVERLAP_BUCKETS - b0 < OVL_LANES ? OVERLAP_BUCKETS - b0 : OVL_LANES, len[OVL_LANES], more = 0;
        Pair *p[OVL_LANES], *seg[OVL_LANES][24];
        for (uint32_t j = 0; j < m; j++) {
            p[j] = bk[b0 + j];
            len[j] = 0;
            more |= p[j] != NULL;
        }
        while (more) {
            more = 0;
            for (uint32_t j = 0; j < m; j++)
                if (p[j] && len[j] < 24) {
                    seg[j][len[j]++] = p[j];
                    p[j] = p[j]->next;
                    more |= p[j] && len[j] < 24;
                }
        }
        for (uint32_t j = 0; j < m; j++) {
            for (uint32_t i = 0; i < len[j] && n < ORD_MAX; i++)
                g_ord[n++] = seg[j][i];
            for (Pair *e = p[j]; e && n < ORD_MAX; e = e->next)
                g_ord[n++] = e;
        }
    }
    g_nord = n;
    g_walks++;
    g_walk_recs += n;
    for (uint32_t i = 0; i < n && i < 16; i++) {
        __builtin_prefetch(g_ord[i]);
        __builtin_prefetch((const uint8_t *)g_ord[i] + 0x33);
    }
}
static inline uint32_t ovl_ahead(const Pair *r, uint32_t k, int owners)
{
    if (k < g_nord && g_ord[k] != r) {
        uint32_t i = k + 1, end = k + 8 < g_nord ? k + 8 : g_nord;
        while (i < end && g_ord[i] != r)
            i++;
        if (i >= end) {
            g_walk_lost++;
            return k;
        }
        k = i;
    }
    if (k + 16 < g_nord) {
        const uint8_t *f = (const uint8_t *)g_ord[k + 16];
        __builtin_prefetch(f);
        __builtin_prefetch(f + 0x33);
    }
    if (k + 8 < g_nord) {
        const Pair *f = g_ord[k + 8];
        __builtin_prefetch(f->a + 4);
        __builtin_prefetch(f->a + 0x10);
        __builtin_prefetch(f->b + 4);
        __builtin_prefetch(f->b + 0x10);
    }
    if (owners && k + 4 < g_nord) {
        const Pair *f = g_ord[k + 4];
        if (f->pprev) {
            __builtin_prefetch(OWNER(f->a));
            __builtin_prefetch(OWNER(f->b));
        }
    }
    return k + 1;
}
static inline Pair *ovl_next(uint8_t *sap)
{
    uint32_t *idx = (uint32_t *)(sap + OFS_OVL_IDX);
    Pair **cur = (Pair **)(sap + OFS_OVL_CUR), **bk = (Pair **)(sap + OFS_OVERLAPS);
    while (!*cur) {
        uint32_t i = *idx + 1;
        if (i == OVERLAP_BUCKETS)
            return NULL;
        *idx = i;
        *cur = bk[i];
    }
    Pair *r = *cur;
    *cur = r->next;
    return r;
}
void sap_prepass_c(uint8_t *sap)
{
    if (g_ndops)
        defer_flush();
    Pair **bk = (Pair **)(sap + OFS_OVERLAPS);
    ovl_collect(bk);
    *(uint32_t *)(sap + OFS_OVL_IDX) = 0;
    *(Pair **)(sap + OFS_OVL_CUR) = bk[0];
    uint32_t k = 0;
    for (Pair *r; (r = ovl_next(sap));) {
        k = ovl_ahead(r, k, 0);
        uint8_t *pa = r->a;
        if (!MOVED(pa) && !MOVED(r->b))
            continue;
        if (OWNER(pa) && OWNER(r->b)) {
            r->count = 0;
            continue;
        }
        Pair **cur = (Pair **)(sap + OFS_OVL_CUR);
        if (*cur == r)
            *cur = r->next;
        if (r->next)
            r->next->pprev = r->pprev;
        *r->pprev = r->next;
        r->pprev = NULL;
        r->next = *(Pair **)(sap + OFS_OVL_FREE);
        *(Pair **)(sap + OFS_OVL_FREE) = r;
    }
}
__asm__(".intel_syntax noprefix\n"
        ".globl _sap_prepass_stub\n"
        "_sap_prepass_stub:\n"
        "  push ecx\n"
        "  push ecx\n"
        "  call _sap_prepass_c\n"
        "  add esp, 4\n"
        "  pop ecx\n"
        "  ret\n"
        ".att_syntax\n");
void sap_prepass_stub(void);
static inline void x87_neg3(float *out, const float *in)
{
    __asm__ volatile("flds %1\n\tfchs\n\tfstps %0" : "=m"(out[0]) : "m"(in[0]));
    __asm__ volatile("flds %1\n\tfchs\n\tfstps %0" : "=m"(out[1]) : "m"(in[1]));
    __asm__ volatile("flds %1\n\tfchs\n\tfstps %0" : "=m"(out[2]) : "m"(in[2]));
}
static void THISCALL hk_ovl_walk(uint8_t *sap)
{
    if (g_ndops)
        defer_flush();
    if (g_cfg.collide_memo)
        collide_walk_enter();
    Pair **bk = (Pair **)(sap + OFS_OVERLAPS);
    ovl_collect(bk);
    *(uint32_t *)(sap + OFS_OVL_IDX) = 0;
    *(Pair **)(sap + OFS_OVL_CUR) = bk[0];
    uint32_t k = 0;
    for (Pair *r; (r = ovl_next(sap));) {
        k = ovl_ahead(r, k, 1);
        uint8_t *pa = r->a;
        if (!OWNER(pa))
            continue;
        uint8_t *pb = r->b;
        if (!OWNER(pb))
            continue;
        void *p = &r->a_pprev, *q = &r->b_pprev;
        if (r->count == 0) {
            void *oa = OWNER(pa);
            void **vta = *(void ***)oa;
            void *other = ovl_object(OWNER(pb));
            uint8_t hit = ovl_test(OWNER(r->a), vta, other, p, q);
            r->count = hit ? 1 : 2;
        }
        if (r->count == 2)
            continue;
        {
            void *oa = OWNER(r->a);
            void **vta = *(void ***)oa;
            void *other = ovl_object(OWNER(r->b));
            ovl_hit(OWNER(r->a), vta, other, p, q);
        }
        uint8_t *qa = r->a;
        if (!OWNER(qa))
            continue;
        uint8_t *qb = r->b;
        if (!OWNER(qb))
            continue;
        float neg[3];
        x87_neg3(neg, (const float *)q);
        void *ob = OWNER(qb);
        void **vtb = *(void ***)ob;
        void *other = ovl_object(OWNER(qa));
        ovl_hit(OWNER(r->b), vtb, other, p, neg);
    }
    if (g_cfg.collide_memo)
        collide_walk_leave();
}
int sap_prefetch_install(void)
{
    static const uint8_t getobj[4] = {0x8d, 0x41, 0x90, 0xc3};
    static const uint8_t test[15] = {0xff, 0x74, 0x24, 0x04, 0x83, 0xc1, 0x90, 0xe8, 0x6c, 0xf2, 0xff, 0xff, 0xc2, 0x0c,
                                     0x00};
    g_obj_fast = !memcmp((const void *)VA_OBJ_GETOBJ, getobj, sizeof getobj) &&
                 !memcmp((const void *)VA_OBJ_TEST, test, sizeof test);
    void *unused;
    if (!hook_create(VA_OVL_PREPASS, (void *)sap_prepass_stub, &unused))
        return 0;
    if (!hook_create(VA_OVL_WALK, (void *)hk_ovl_walk, &unused)) {
        MH_RemoveHook((LPVOID)VA_OVL_PREPASS);
        return 0;
    }
    return 1;
}
void sap_prefetch_report(void)
{
    tlog("sap prefetch: %lu walks, %lu records listed, %lu out of step (total)", g_walks, g_walk_recs,
         g_walk_lost);
}
void collision_report(void)
{
    if (!g_mode)
        return;
    if (g_mode == 2)
        tlog("pair slots: peak %lu pairs, %lu grows (last %.1f ms), %lu checks - verify: %s", g_peak, g_grows,
             g_grow_ms, g_checks, g_bad ? "MISMATCHES" : "0 mismatches");
    else
        tlog("pair slots: peak %lu pairs, %lu grows (last %.1f ms)", g_peak, g_grows, g_grow_ms);
}
static uint8_t *sap_object(void)
{
    uint8_t *sub = *(uint8_t **)VA_COLLISION_SUBSYS;
    return sub ? *(uint8_t **)(sub + 0x10) : NULL;
}
static void table_load(Pair *const *buckets, uint32_t n, unsigned *entries, unsigned *used, unsigned *longest)
{
    *entries = *used = *longest = 0;
    for (uint32_t i = 0; i < n; i++) {
        unsigned len = 0;
        for (const Pair *e = buckets[i]; e && len < 100000; e = e->next)
            len++;
        *entries += len;
        *used += len != 0;
        if (len > *longest)
            *longest = len;
    }
}
void collision_stats(void)
{
    uint8_t *sap = sap_object();
    if (!sap)
        return;
    unsigned pe, pu, pl, oe, ou, ol;
    Table *t = table_find(sap);
    table_load((Pair *const *)(sap + OFS_OVERLAPS), OVERLAP_BUCKETS, &oe, &ou, &ol);
    if (t && t->slots) {
        uint32_t n = 1u << t->bits, mask = n - 1, live = 0, maxd = 0;
        uint64_t dist = 0;
        for (uint32_t i = 0; i < n; i++)
            if (t->slots[i].rec) {
                uint32_t d = (i - slot_home(t, t->slots[i].ida, t->slots[i].idb)) & mask;
                live++;
                dist += d;
                if (d > maxd)
                    maxd = d;
            }
        tlog("sap: %u pairs in %u slots (load %.2f, probe avg %.2f max %u from the line start) | %u overlaps (chain "
             "avg %.1f max %u) | axes %d | %ld add/remove calls",
             live, n, (double)live / n, live ? (double)dist / live : 0.0, maxd, oe, ou ? (double)oe / ou : 0.0, ol,
             *(int *)(sap + OFS_AXES), g_pair_calls);
        g_pair_calls = 0;
        return;
    }
    if (t)
        table_load(t->buckets, 1u << g_bits, &pe, &pu, &pl);
    else
        table_load((Pair *const *)(sap + OFS_PAIRS), PAIR_BUCKETS, &pe, &pu, &pl);
    tlog("sap: %u pairs (%u buckets used, chain avg %.1f max %u) | %u overlaps (chain avg %.1f max %u) | axes %d | "
         "%ld add/remove calls",
         pe, pu, pu ? (double)pe / pu : 0.0, pl, oe, ou ? (double)oe / ou : 0.0, ol, *(int *)(sap + OFS_AXES),
         g_pair_calls);
    g_pair_calls = 0;
}
