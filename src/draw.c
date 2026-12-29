/* Faster stand-ins for the drawing that follows once trees are placed:
 * see-through triangles, and PowerRender's walk over the soldiers' lists. */
#include <emmintrin.h>
#include "fastmath.h"

#define F(p, o) (*(float *)((char *)(p) + (o)))
#define I(p, o) (*(int *)((char *)(p) + (o)))
#define P(p, o) (*(char **)((char *)(p) + (o)))
#define G(T, a) (*(T *)(a))             /* PowerRender's own data; it always sits at 10000000 here */

static inline void fetch(const void *p) { _mm_prefetch((const char *)p, _MM_HINT_T0); }

/* AddFogVertex */
static inline int fogAlpha(float z)
{
    float f = 0;
    if (G(float, 0x10270a6c) < z) f = 1;
    else if (G(float, 0x10270a70) < z) {
        f = (z - G(float, 0x10270a70)) * G(float, 0x10270a74);
        if (f > 1) f = 1;
    }
    f = 1 - f;
    return (int)(f * 255.0);
}

/* PREngine::Graphics_LoadTriangle: turns three corners into Direct3D's form */
void THISCALL fastTriangle(char *self, const char *a, const char *b, const char *c)
{
    const char *from[3] = { a, b, c }, *range = P(self, 0x8675);
    int n = G(int, 0x10306aeb), k, one = G(unsigned char, 0x10270b94);
    int fog = G(int, 0x10270a78) && G(int, 0x10270ac9), tint = 0;
    char *to = (char *)0x102d654b + n * 0x60;
    float low = F(range, 0x28), span = F(range, 0x2c) - low;
    float za = G(float, 0x1025f9f2), zb = G(float, 0x1025fa02);
    if (fog) tint = G(unsigned char, 0x1025f77e) << 16 | G(unsigned char, 0x1025f782) << 8 | G(unsigned char, 0x1025f786);
    for (k = 0; k < 3; k++, to += 0x20) {
        const char *v = from[k];
        int w[4];
        _mm_storeu_si128((__m128i *)w, _mm_cvtps_epi32(_mm_loadu_ps((const float *)(v + 0xc))));    /* red, green, blue, - */
        w[3] = _mm_cvtss_si32(_mm_load_ss((const float *)(v + 0x1c)));
        _mm_storel_epi64((__m128i *)to, _mm_loadl_epi64((const __m128i *)v));
        F(to, 8) = (F(v, 8) * za + zb) * F(v, 0x20) * span + low;
        F(to, 0xc) = one ? 1.0f : F(v, 0x20);
        I(to, 0x10) = (((w[3] << 8 | w[0]) << 8 | w[1]) << 8) | w[2];
        I(to, 0x14) = fog ? fogAlpha(F(v, 8)) << 24 | tint : 0;
        _mm_storel_epi64((__m128i *)(to + 0x18), _mm_loadl_epi64((const __m128i *)(v + 0x24)));
    }
    G(int, 0x10306aeb) = n + 1;
}

/* The same, as called for sorted see-through triangles. They lie all over a
 * large array, in the order given at 10306b7f, so fetch the ones coming up. */
void THISCALL fastStored(char *self, const char *a, const char *b, const char *c)
{
    static int at;
    const int *order = G(const int *, 0x10306b7f);
    const char *all = P(self, 0xb521);
    int n = G(int, 0x10259edd), i = (int)(a - all) / 0x178, k;
    if (at + 1 < n && order[at + 1] == i) at++;
    else if (n && order[0] == i) {
        at = 0;
        for (k = 1; k < 8 && k < n; k++) {
            const char *p = all + order[k] * 0x178;
            int o;
            for (o = 0; o < 0x178; o += 64) fetch(p + o);
        }
    }
    if (at + 8 < n) {
        const char *p = all + order[at + 8] * 0x178;
        fetch(p); fetch(p + 0x40); fetch(p + 0x80); fetch(p + 0xc0); fetch(p + 0x100); fetch(p + 0x140); fetch(p + 0x174);
    }
    fastTriangle(self, a, b, c);
}

/* PRGameEngine::QueueEntities: puts every live thing in its queue. The lists
 * are long and scattered; last frame's order says what to fetch next. */
typedef struct Link { struct Link *next, *prev; char *item; } Link;
#define MAXLINKS 65536
void THISCALL fastQueue(char *self)
{
    static struct { Link *link; char *item; } order[MAXLINKS + 16];
    Link *l, *end = (Link *)0x1026069b;
    const char *view;
    int first, k = 0;
    for (l = end->next; l != end; l = l->next) I(l->item, 0x284) = I(l->item, 0x280);
    end = (Link *)0x102606ab;
    l = end->next;
    first = G(int, 0x102c9517);
    G(int, 0x102c9517) = 1;
    for (; l != end; l = l->next) {
        char *e = l->item, *queue;
        int show = 1;
        if (k < MAXLINKS) {
            order[k].link = l;
            order[k].item = e;
            fetch(order[k + 12].link);
            fetch(order[k + 12].item + 0x3c);
            fetch(order[k + 12].item + 0xe0);
            fetch(order[k + 12].item + 0x138);
            k++;
        }
        if (!G(int, 0x102c9513)) show = (first + (first == 0) * 2) & *(unsigned char *)(e + 0x60);
        view = P(self, 0xc);
        if (view && I(view, 0x40ac) && P(e, 0x138) && I(P(e, 0x138), 0x150) != G(int, 0x10257029)) show = 0;
        if (e[0x3c] & 1) show = 0;
        queue = P(e, 0xe0);
        if (!queue) continue;
        if (show) {
            char **slot;
            queue += 0x280;
            slot = (char **)P(queue, 4);
            if ((unsigned)slot < (unsigned)P(queue, 8)) {
                P(queue, 4) = (char *)(slot + 1);
                if (slot) *slot = e;
            } else
                ((void (THISCALL *)(void *, void *, void *))0x1002e0f0)(queue, slot, &e);
        } else if (I(queue, 0x130))
            ((void (THISCALL *)(void *))0x100c08b0)(e);
    }
}
