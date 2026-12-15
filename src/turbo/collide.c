#include "turbo.h"
#include <string.h>
#define VA_FIND_AMPU    0x0068c4a6u
#define VA_PART_POS     0x00ad22f0u
#define VA_STR_COPY     0x00435f30u
#define VA_STR_RELEASE  0x00435d50u
#define VA_OBJ_DTOR     0x0069a760u
#define OFS_BEHAVIORS   0x24c
#define OFS_STATUS      0x94
#define MAX_COLLIDE     4
#define OBJ_SLOTS       8192
#define POS_SLOTS       4096
#define F_LIST          1
#define F_AMPU          2
#define F_LONG          4
typedef void *(THISCALL *GetCollideFn)(void *bmi);
typedef void(THISCALL *CollideFn)(void *cmi, void *other, void *p, void *q);
typedef void(THISCALL *OnCollideFn)(void *iface, void *other, void *p, void *q);
typedef void *(THISCALL *AmpuFn)(void *obj);
typedef uint32_t *(__cdecl *PartPosFn)(uint32_t *out, const uint32_t *pos, const uint8_t *part, uint32_t angle);
typedef void(THISCALL *DtorFn)(void *obj);
typedef struct {
    uint32_t gen;
    uint8_t *obj;
    void *ampu;
    uint8_t flags, n, pad[2];
    void *c[MAX_COLLIDE];
} ObjEnt;

typedef struct {
    uint32_t k[8];
    uint32_t v[3];
    uint32_t pad[5];
} PosEnt;
static ObjEnt g_obj[OBJ_SLOTS] __attribute__((aligned(64)));
static PosEnt g_pos[POS_SLOTS] __attribute__((aligned(64)));
static uint32_t g_gen = 1;
static LONG g_depth;
static DWORD g_tid;
static int g_mode;
static unsigned long g_walks, g_dtors, g_leaks;
static unsigned long g_oc_calls, g_oc_lists, g_oc_long, g_oc_bad;
static unsigned long g_am_hits, g_am_miss, g_am_bad;
static unsigned long g_pp_hits, g_pp_miss, g_pp_bad;
static inline int cm_active(void) { return g_depth > 0 && cur_tid() == g_tid; }
void collide_walk_enter(void)
{
    DWORD t = cur_tid();
    if (g_depth > 0) {
        if (t == g_tid)
            g_depth++;
        return;
    }
    g_tid = t;
    g_gen++;
    g_depth = 1;
    g_walks++;
}
void collide_walk_leave(void)
{
    if (g_depth > 0 && cur_tid() == g_tid)
        g_depth--;
}
void collide_memo_phase(void)
{
    if (g_depth) {
        if (g_leaks++ < 4)
            tlog("collide memo: walk depth %ld at a logic phase start - reset", (long)g_depth);
        g_depth = 0;
    }
}
static inline ObjEnt *obj_ent(uint8_t *obj)
{
    ObjEnt *e = &g_obj[((uint32_t)(uintptr_t)obj * 0x9e3779b1u) >> 19];
    if (e->gen != g_gen || e->obj != obj) {
        e->gen = g_gen;
        e->obj = obj;
        e->flags = 0;
    }
    return e;
}
static unsigned collide_list(uint8_t *obj, void **c, unsigned max)
{
    unsigned n = 0;
    for (void **m = *(void ***)(obj + OFS_BEHAVIORS); *m; m++) {
        uint8_t *bmi = (uint8_t *)*m + 0xc;
        void *ci = ((GetCollideFn)(*(void ***)bmi)[1])(bmi);
        if (ci) {
            if (n < max)
                c[n] = ci;
            n++;
        }
    }
    return n;
}
void collide_obj(void *iface, void *other, void *p, void *q)
{
    uint8_t *self = (uint8_t *)iface, *oth = (uint8_t *)other;
    if (!cm_active()) {
        ((OnCollideFn)VA_OBJ_ONCOLLIDE)(iface, other, p, q);
        return;
    }
    if (*(uint32_t *)(self + 0x434) == *(uint32_t *)(oth + 0x74))
        return;
    if (*(uint32_t *)(oth + 0x4a4) && *(uint32_t *)(self + 4))
        return;
    uint8_t *obj = self - 0x70;
    ObjEnt *e = obj_ent(obj);
    g_oc_calls++;
    void *c[MAX_COLLIDE];
    unsigned n;
    if (!(e->flags & F_LIST)) {
        g_oc_lists++;
        n = collide_list(obj, e->c, MAX_COLLIDE);
        e->flags |= n > MAX_COLLIDE ? F_LIST | F_LONG : F_LIST;
        e->n = (uint8_t)(n > MAX_COLLIDE ? 0 : n);
    } else if (g_mode == 2 && !(e->flags & F_LONG)) {
        n = collide_list(obj, c, MAX_COLLIDE);
        if ((n != e->n || memcmp(c, e->c, n * sizeof c[0])) && g_oc_bad++ < 8)
            tlog("collide memo: module list MISMATCH object %p: remembered %u, walk %u", (void *)obj, (unsigned)e->n,
                 n);
        if (n <= MAX_COLLIDE) {
            for (unsigned i = 0; i < n; i++)
                e->c[i] = c[i];
            e->n = (uint8_t)n;
        } else {
            e->flags |= F_LONG;
            e->n = 0;
        }
    }
    if (e->flags & F_LONG) {
        g_oc_long++;
        ((OnCollideFn)VA_OBJ_ONCOLLIDE)(iface, other, p, q);
        return;
    }
    n = e->n;
    for (unsigned i = 0; i < n; i++)
        c[i] = e->c[i];
    for (unsigned i = 0; i < n; i++) {
        if (*(volatile uint32_t *)(obj + OFS_STATUS) & 0x10)
            break;
        ((CollideFn)(*(void ***)c[i])[0])(c[i], other, p, q);
    }
}
static void *THISCALL m_ampu(void *obj)
{
    if (!cm_active())
        return ((AmpuFn)VA_FIND_AMPU)(obj);
    ObjEnt *e = obj_ent((uint8_t *)obj);
    if (e->flags & F_AMPU) {
        g_am_hits++;
        if (g_mode != 2)
            return e->ampu;
        void *m = ((AmpuFn)VA_FIND_AMPU)(obj);
        if (m != e->ampu && g_am_bad++ < 8)
            tlog("collide memo: findModule(AMPU) MISMATCH object %p: remembered %p, game %p", obj, e->ampu, m);
        return m;
    }
    g_am_miss++;
    void *m = ((AmpuFn)VA_FIND_AMPU)(obj);
    e = obj_ent((uint8_t *)obj);
    e->ampu = m;
    e->flags |= F_AMPU;
    return m;
}
static uint32_t *__cdecl m_partpos(uint32_t *out, const uint32_t *pos, const uint8_t *part, uint32_t angle)
{
    if (!cm_active())
        return ((PartPosFn)VA_PART_POS)(out, pos, part, angle);
    uint16_t cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    const uint32_t *off = (const uint32_t *)(part + 0x10);
    uint32_t k[8] = {pos[0], pos[1], pos[2], angle, off[0], off[1], off[2], cw};
    PosEnt *e = &g_pos[pm_hash((uint32_t)(uintptr_t)part, (uint32_t)(uintptr_t)pos) & (POS_SLOTS - 1)];
    if (!memcmp(e->k, k, sizeof k)) {
        g_pp_hits++;
        if (g_mode != 2) {
            out[0] = e->v[0];
            out[1] = e->v[1];
            out[2] = e->v[2];
            return out;
        }
        uint32_t v[3] = {e->v[0], e->v[1], e->v[2]};
        ((PartPosFn)VA_PART_POS)(out, pos, part, angle);
        if (memcmp(v, out, sizeof v) && g_pp_bad++ < 8)
            tlog("collide memo: part position MISMATCH part %p: remembered %08lx %08lx %08lx, game %08lx %08lx %08lx",
                 (const void *)part, (unsigned long)v[0], (unsigned long)v[1], (unsigned long)v[2],
                 (unsigned long)out[0], (unsigned long)out[1], (unsigned long)out[2]);
        return out;
    }
    g_pp_miss++;
    ((PartPosFn)VA_PART_POS)(out, pos, part, angle);
    memcpy(e->k, k, sizeof k);
    e->v[0] = out[0];
    e->v[1] = out[1];
    e->v[2] = out[2];
    return out;
}
__asm__(".intel_syntax noprefix\n"
        ".globl _str_copy_noref\n"
        "_str_copy_noref:\n"
        "  mov eax, [esp+4]\n"
        "  mov eax, [eax]\n"
        "  mov [ecx], eax\n"
        "  mov eax, ecx\n"
        "  ret 4\n"
        ".globl _str_release_noref\n"
        "_str_release_noref:\n"
        "  mov dword ptr [ecx], 0\n"
        "  ret\n"
        ".att_syntax\n");
void str_copy_noref(void);
void str_release_noref(void);
static void THISCALL m_obj_dtor(void *obj)
{
    int in = cm_active();
    if (in) {
        g_gen++;
        g_dtors++;
    }
    ((DtorFn)VA_OBJ_DTOR)(obj);
    if (in)
        g_gen++;
}

static int call_site_ok(uintptr_t site, uintptr_t expect)
{
    const uint8_t *p = (const uint8_t *)site;
    return p[0] == 0xe8 && site + 5 + (uintptr_t)(intptr_t) * (const int32_t *)(p + 1) == expect;
}
static void call_site_set(uintptr_t site, void *fn)
{
    DWORD old;
    VirtualProtect((void *)(site + 1), 4, PAGE_EXECUTE_READWRITE, &old);
    *(int32_t *)(site + 1) = (int32_t)((uintptr_t)fn - (site + 5));
    VirtualProtect((void *)(site + 1), 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void *)site, 5);
}
static const struct {
    uintptr_t site, target;
    void *fn;
} g_sites[] = {
    {0x0068d4deu, VA_FIND_AMPU, (void *)m_ampu},
    {0x006950bcu, VA_FIND_AMPU, (void *)m_ampu},
    {0x00ad2d3cu, VA_PART_POS, (void *)m_partpos},
    {0x00ad2e55u, VA_PART_POS, (void *)m_partpos},
    {0x00ad2d9fu, VA_STR_COPY, (void *)str_copy_noref},
    {0x00ad2ea8u, VA_STR_COPY, (void *)str_copy_noref},
    {0x00ad2fc6u, VA_STR_RELEASE, (void *)str_release_noref},
    {0x00ad2feeu, VA_STR_RELEASE, (void *)str_release_noref},
    {0x0069ab8eu, VA_OBJ_DTOR, (void *)m_obj_dtor},
};
int collide_memo_install(int mode)
{
    static const uint8_t oncollide[0x6c] = {
        0x8b, 0x44, 0x24, 0x04, 0x53, 0x8b, 0xd9, 0x8b, 0x8b, 0x34, 0x04, 0x00, 0x00, 0x3b, 0x48, 0x74, 0x74, 0x56,
        0x83, 0xb8, 0xa4, 0x04, 0x00, 0x00, 0x00, 0x74, 0x06, 0x83, 0x7b, 0x04, 0x00, 0x75, 0x47, 0x56, 0x8b, 0xb3,
        0xdc, 0x01, 0x00, 0x00, 0x8b, 0x06, 0x85, 0xc0, 0x74, 0x39, 0x57, 0x8d, 0x48, 0x0c, 0x8b, 0x01, 0xff, 0x50,
        0x04, 0x8b, 0xf8, 0x85, 0xff, 0x74, 0x20, 0x6a, 0x04, 0x8d, 0x4b, 0x90, 0xe8, 0xe2, 0xee, 0xdb, 0xff, 0x84,
        0xc0, 0x75, 0x1b, 0xff, 0x74, 0x24, 0x18, 0x8b, 0x07, 0xff, 0x74, 0x24, 0x18, 0x8b, 0xcf, 0xff, 0x74, 0x24,
        0x18, 0xff, 0x10, 0x83, 0xc6, 0x04, 0x8b, 0x06, 0x85, 0xc0, 0x75, 0xc9, 0x5f, 0x5e, 0x5b, 0xc2, 0x0c, 0x00};
    static const uint8_t status[0x25] = {
        0x8b, 0x54, 0x24, 0x04, 0x33, 0xc0, 0x56, 0x8b, 0xf1, 0x40, 0x8b, 0xca, 0x83, 0xe1, 0x1f, 0xd3, 0xe0, 0xc1,
        0xea, 0x05, 0x23, 0x84, 0x96, 0x94, 0x00, 0x00, 0x00, 0x5e, 0xf7, 0xd8, 0x1b, 0xc0, 0xf7, 0xd8, 0xc2, 0x04,
        0x00};
    if (memcmp((const void *)VA_OBJ_ONCOLLIDE, oncollide, sizeof oncollide) ||
        memcmp((const void *)0x0044ddecu, status, sizeof status)) {
        tlog("collide memo: unexpected code at Object::onCollide - off");
        return 0;
    }
    unsigned i, n = sizeof g_sites / sizeof g_sites[0];
    for (i = 0; i < n && call_site_ok(g_sites[i].site, g_sites[i].target); i++)
        ;
    if (i < n) {
        tlog("collide memo: unexpected call at %08lx - off", (unsigned long)g_sites[i].site);
        return 0;
    }
    for (i = 0; i < n; i++)
        call_site_set(g_sites[i].site, g_sites[i].fn);
    g_mode = mode;
    return 1;
}
void collide_memo_report(void)
{
    int bad = g_oc_bad || g_am_bad || g_pp_bad;
    tlog("collide memo: %lu walks, Object::onCollide %lu (module lists walked %lu, long %lu), findModule(AMPU) "
         "remembered / found %lu / %lu, part position %lu / %lu, %lu objects destroyed in a walk (total)%s",
         g_walks, g_oc_calls, g_oc_lists, g_oc_long, g_am_hits, g_am_miss, g_pp_hits, g_pp_miss, g_dtors,
         g_mode == 2 ? (bad ? " - verify: MISMATCHES" : " - verify: 0 mismatches") : "");
}
