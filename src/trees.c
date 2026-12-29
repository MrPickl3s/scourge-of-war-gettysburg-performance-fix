/* Faster stand-ins for work done once per tree. Unlike fastmath.c these may use
 * the SSE registers. */
#include <string.h>
#include <immintrin.h>
#include "fastmath.h"

typedef unsigned long long u64;
typedef unsigned int u32;
int g_avx2;

/* The 27 digits after the point of a / b, with the game's own rounding, for
 * a < b and 2^28 <= b < 2^60. The game takes away b>>1, b>>2 ... b>>27, each
 * with its low bits dropped, wherever that still fits. So: estimate the digits
 * q, work out exactly what the dropped bits add up to for those digits, and
 * check that what is left lies between 0 and b>>27. Only the game's digits can
 * pass, because each piece is at least twice the next. Returns -1 if no
 * nearby estimate passes; *left says whether anything remained. */
__attribute__((target("avx2"))) int fracAvx2(u64 a, u64 b, u32 *left)
{
    static const u32 sh[32] __attribute__((aligned(32))) = { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,31,31,31,31,31 };
    const __m128d two52 = _mm_set_sd(4503599627370496.0), two84 = _mm_set_sd(19342813113834066795298816.0);
    const __m128i e52 = _mm_cvtsi32_si128(0x43300000), e84 = _mm_cvtsi32_si128(0x45300000);
    __m128d x, y;
    __m256i vb = _mm256_set1_epi32((u32)b), m27 = _mm256_set1_epi32(0x7ffffff), one = _mm256_set1_epi32(1);
    __m256i s0 = _mm256_load_si256((const __m256i *)sh), s1 = _mm256_load_si256((const __m256i *)(sh + 8)),
            s2 = _mm256_load_si256((const __m256i *)(sh + 16)), s3 = _mm256_load_si256((const __m256i *)(sh + 24));
    u32 q, bl = (u32)b, bh = (u32)(b >> 32);
    int k;
    x = _mm_add_sd(_mm_sub_sd(_mm_castsi128_pd(_mm_unpacklo_epi32(_mm_cvtsi32_si128((u32)(a >> 32)), e84)), two84),
                   _mm_sub_sd(_mm_castsi128_pd(_mm_unpacklo_epi32(_mm_cvtsi32_si128((u32)a), e52)), two52));
    y = _mm_add_sd(_mm_sub_sd(_mm_castsi128_pd(_mm_unpacklo_epi32(_mm_cvtsi32_si128(bh), e84)), two84),
                   _mm_sub_sd(_mm_castsi128_pd(_mm_unpacklo_epi32(_mm_cvtsi32_si128(bl), e52)), two52));
    q = _mm_cvttsd_si32(_mm_mul_sd(_mm_div_sd(x, y), _mm_set_sd(134217728.0)));
    for (k = 0; k < 5 && q < 0x8000000; k++) {
        /* lane s holds digit bit s of q; its piece is b >> (27-s), and the bits
         * dropped from it, times 2^27, are (b << s) mod 2^27 */
        __m256i vq = _mm256_set1_epi32(q), t;
        __m128i h;
        long long v;
#define LANES(s) _mm256_and_si256(_mm256_and_si256(_mm256_sllv_epi32(vb, s), m27), \
                                  _mm256_sub_epi32(_mm256_setzero_si256(), _mm256_and_si256(_mm256_srlv_epi32(vq, s), one)))
        t = _mm256_add_epi32(_mm256_add_epi32(LANES(s0), LANES(s1)), _mm256_add_epi32(LANES(s2), LANES(s3)));
#undef LANES
        h = _mm_add_epi32(_mm256_castsi256_si128(t), _mm256_extracti128_si256(t, 1));
        h = _mm_add_epi32(h, _mm_shuffle_epi32(h, 0x4e));
        h = _mm_add_epi32(h, _mm_shuffle_epi32(h, 0xb1));
        v = (long long)((a << 27) - ((u64)q * bl + ((u64)(q * bh) << 32)) + (u32)_mm_cvtsi128_si32(h));
        if (v < 0) { q--; continue; }
        if ((u64)v >> 27 >= b >> 27) { q++; continue; }
        *left = v != 0;
        return q;
    }
    return -1;
}

/* Is a point inside the four-sided area the camera sees? Same test as the
 * game's, but in ordinary numbers with the slopes worked out once. Within a
 * hair of an edge, or with odd sizes, it returns -1 and the game's own routine
 * decides. Numbers under 2^52 are exact in a double. */
static __m128d vecD(const i64 *p)       /* two 64-bit numbers, each under 2^52 */
{
    const __m128i bias = _mm_set_epi32(0x43380000, 0, 0x43380000, 0);
    __m128i v = _mm_unpacklo_epi64(_mm_unpacklo_epi32(_mm_cvtsi32_si128(((int *)p)[0]), _mm_cvtsi32_si128(((int *)p)[1])),
                                   _mm_unpacklo_epi32(_mm_cvtsi32_si128(((int *)p)[2]), _mm_cvtsi32_si128(((int *)p)[3])));
    return _mm_sub_pd(_mm_castsi128_pd(_mm_add_epi64(v, bias)), _mm_castsi128_pd(bias));
}

#define FITS(v) ((v) < (1ll << 50) && (v) > -(1ll << 50))
static double x[4], y[4], slope[4], low[2], high[2];
static int usable = -1;

static inline int viewAt(double px, double py)
{
    int i, j, in = 0;
    if (px < low[0] || px > high[0] || py < low[1] || py > high[1]) return 0;
    for (i = 0, j = 3; i < 4; j = i++) {
        double cross;
        if ((y[i] >= py) == (y[j] >= py)) continue;
        cross = x[i] - slope[i] * (y[i] - py) - px;
        if (cross < 1048576.0 && cross > -1048576.0) return -1;
        in ^= cross > 0;
    }
    return in;
}

int THISCALL fastView(const void *self, const i64 *at)
{
    static i64 seen[8];
    const i64 *box = (const i64 *)((const char *)self + 8);
    __m128i d = _mm_and_si128(
        _mm_and_si128(_mm_cmpeq_epi32(_mm_loadu_si128((__m128i *)box), _mm_loadu_si128((__m128i *)seen)),
                      _mm_cmpeq_epi32(_mm_loadu_si128((__m128i *)(box + 2)), _mm_loadu_si128((__m128i *)(seen + 2)))),
        _mm_and_si128(_mm_cmpeq_epi32(_mm_loadu_si128((__m128i *)(box + 4)), _mm_loadu_si128((__m128i *)(seen + 4))),
                      _mm_cmpeq_epi32(_mm_loadu_si128((__m128i *)(box + 6)), _mm_loadu_si128((__m128i *)(seen + 6)))));
    int i, j;
    __m128d p;
    if (_mm_movemask_epi8(d) != 0xffff || usable < 0) {
        memcpy(seen, box, sizeof seen);
        usable = 1;
        for (i = 0; i < 8; i++) if (!FITS(seen[i])) usable = 0;
        if (usable) for (i = 0, j = 3; i < 4; j = i++) { x[i] = (double)seen[2 * i]; y[i] = (double)seen[2 * i + 1]; }
        if (usable) for (i = 0, j = 3; i < 4; j = i++) {
            double dy = y[j] - y[i];
            /* a nearly level edge would magnify the game's rounding */
            slope[i] = dy > 268435456.0 || dy < -268435456.0 ? (x[j] - x[i]) / dy : 0;
            if (y[i] != y[j] && slope[i] == 0 && x[i] != x[j]) usable = 0;
            /* the game's product of the two distances must fit its numbers */
            if ((x[j] - x[i]) * dy > 1.0e27 || (x[j] - x[i]) * dy < -1.0e27) usable = 0;
        }
        low[0] = high[0] = x[0]; low[1] = high[1] = y[0];
        for (i = 1; i < 4; i++) {
            if (x[i] < low[0]) low[0] = x[i];
            if (x[i] > high[0]) high[0] = x[i];
            if (y[i] < low[1]) low[1] = y[i];
            if (y[i] > high[1]) high[1] = y[i];
        }
        for (i = 0; i < 2; i++) { low[i] -= 268435456.0; high[i] += 268435456.0; }
    }
    if (!usable || !FITS(at[0]) || !FITS(at[1])) return -1;
    p = vecD(at);
    return viewAt(_mm_cvtsd_f64(p), _mm_cvtsd_f64(_mm_unpackhi_pd(p, p)));
}

/* ---- the walk through the tree lists ---- */

#define MAXTREES 524288
#define AHEAD    40
typedef struct Tree { unsigned char a, flags, b[26]; float x, y, z; char *kind; } Tree;
typedef struct Node { struct Node *next, *prev; Tree *tree; } Node;
static struct { Node *node; Tree *tree; } order[MAXTREES + 64];     /* as visited in the last frame */
u32 g_treeAt, g_treeHits, g_treeSkips;

static inline void seenTree(Node *n)
{
    static u32 fetched;             /* everything before this entry has been fetched */
    u32 k = g_treeAt, upTo;
    if (k >= MAXTREES) return;
    g_treeAt = k + 1;
    if (order[k].node == n) g_treeHits++;
    order[k].node = n;
    order[k].tree = n->tree;
    if (fetched <= k || fetched > k + AHEAD) fetched = k + 1;
    upTo = fetched + 4 < k + AHEAD ? fetched + 4 : k + AHEAD;
    for (; fetched < upTo; fetched++) {
        _mm_prefetch((const char *)order[fetched].node, _MM_HINT_T0);
        _mm_prefetch((const char *)order[fetched].tree, _MM_HINT_T0);
        _mm_prefetch((const char *)order[fetched].tree + 0x28, _MM_HINT_T0);
    }
}

/* Stands in for the loop's "is it in view" call. "frame" is the loop's stack
 * frame: list head at 0x14, this node at 0x20. If this tree is out of view, it
 * also passes over the trees after it that are clearly out of view, by moving
 * the loop's node on to the last of them. Only list entries that are there now
 * are followed; last frame's order is used for fetching ahead and nothing else. */
int THISCALL treeStep(const void *self, const i64 *at, void **frame, const TreeWorld *w)
{
    Node *n = frame[8], *head = frame[5], *t;
    const char *area;
    const i64 *from = (const i64 *)((const char *)frame + 0x64);
    float cx = 0, cz = 0, size = 0;
    int in, half = 0, wrap, moves;
    seenTree(n);
    in = fastView(self, at);
    if (in < 0) return in;
    if (in) {
        if (!loopPlain((const char *)n->tree)) return in;
        loopTree((char *)n->tree, _mm_cvtsd_f64(vecD(at)) / 268435456.0, _mm_cvtsd_f64(vecD(at + 1)) / 268435456.0, from);
    }
    wrap = *w->wrapTrees;
    area = *w->engine + 0x781c3;
    moves = *(const int *)(area + 12) && !*(const int *)(area + 0x3804);
    if (wrap && moves) {
        const char *cam = *w->camera;
        cx = *(const float *)(cam + 0x84);
        cz = *(const float *)(cam + 0x8c);
        size = *(const float *)(area + 0xa244);
        half = *(const int *)(area + 0xa248);
    }
    while ((t = n->next) != head) {
        const Tree *r = t->tree;
        float px = r->x, pz = r->z;
        if (wrap && moves && !(r->flags & 1)) {
            /* the map repeats: use the copy nearest the camera */
            int dx = _mm_cvtss_si32(_mm_set_ss(px - cx)), dz = _mm_cvtss_si32(_mm_set_ss(pz - cz));
            if ((u32)(dx - half + 1) < 3 || (u32)(dx + half + 1) < 3 || (u32)(dz - half + 1) < 3 || (u32)(dz + half + 1) < 3) break;
            if (dx >= half) px -= size; else if (dx <= -half) px += size;
            if (dz >= half) pz -= size; else if (dz <= -half) pz += size;
        }
        in = viewAt(px * 268435456.0, pz * 268435456.0);
        if (in < 0 || (in && !loopPlain((const char *)r))) break;
        n = t;
        seenTree(n);
        if (in) loopTree((char *)n->tree, px, pz, from);
        else g_treeSkips++;
    }
    frame[8] = n;
    return 0;
}

/* Makes (x, z) one long, for drawing only. The game's version has several long
 * divisions and a root; this may differ from it in the last few of 28 bits. */
int THISCALL fastUnit(i64 *v)
{
    __m128d p, q;
    double a;
    if (!FITS(v[0]) || !FITS(v[1])) return 0;
    if (!v[0] && !v[1]) return 1;                  /* as the game leaves it */
    p = vecD(v);
    q = _mm_mul_pd(p, p);
    a = _mm_cvtsd_f64(q) + _mm_cvtsd_f64(_mm_unpackhi_pd(q, q));
    q = _mm_mul_pd(p, _mm_set1_pd(268435456.0 / _mm_cvtsd_f64(_mm_sqrt_sd(_mm_setzero_pd(), _mm_set_sd(a)))));
    v[0] = _mm_cvtsd_si32(q);
    v[1] = _mm_cvtsd_si32(_mm_unpackhi_pd(q, q));
    return 1;
}

/* PRBoundingSphere::Transform and PRFrustum::ContainsBoundingSphere.
 * A sphere is x, y, z, w, radius. */
void THISCALL fastSphere(const float *self, Matrix m, float *out)
{
    __m128 r = _mm_loadu_ps(m.f);
    float len;
    r = _mm_mul_ps(r, r);
    len = _mm_cvtss_f32(r) + _mm_cvtss_f32(_mm_shuffle_ps(r, r, 0x55)) + _mm_cvtss_f32(_mm_shuffle_ps(r, r, 0xaa));
    len = _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(len))) * self[4];
    fastVec4(out, self, m.f);
    out[4] = len < 0 ? -len : len;
}

int THISCALL fastContains(const float *plane, const float *s)
{
    float x = s[0], y = s[1], z = s[2], r = s[4], d;
    int i;
    for (i = 0; i < 6; i++, plane += 4) {
        d = plane[0] * x + plane[1] * y + plane[2] * z + plane[3];
        if (d < -r) return 0;
        if ((d < 0 ? -d : d) < r) return 2;
    }
    return 1;
}

/* D3DXMatrixTranslation, D3DXMatrixScaling */
float *__stdcall fastMove(float *m, float x, float y, float z)
{
    _mm_storeu_ps(m, _mm_set_ps(0, 0, 0, 1)); _mm_storeu_ps(m + 4, _mm_set_ps(0, 0, 1, 0));
    _mm_storeu_ps(m + 8, _mm_set_ps(0, 1, 0, 0)); _mm_storeu_ps(m + 12, _mm_set_ps(1, z, y, x));
    return m;
}

float *__stdcall fastScale(float *m, float x, float y, float z)
{
    _mm_storeu_ps(m, _mm_set_ps(0, 0, 0, x)); _mm_storeu_ps(m + 4, _mm_set_ps(0, 0, y, 0));
    _mm_storeu_ps(m + 8, _mm_set_ps(0, z, 0, 0)); _mm_storeu_ps(m + 12, _mm_set_ps(1, 0, 0, 0));
    return m;
}

/* D3DXMatrixMultiply, D3DXVec4Transform */
float *__stdcall fastMatMul(float *out, const float *a, const float *b)
{
    __m128 b0 = _mm_loadu_ps(b), b1 = _mm_loadu_ps(b + 4), b2 = _mm_loadu_ps(b + 8), b3 = _mm_loadu_ps(b + 12), r[4], v;
    int i;
    for (i = 0; i < 4; i++) {
        v = _mm_loadu_ps(a + 4 * i);
        r[i] = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(v, v, 0), b0), _mm_mul_ps(_mm_shuffle_ps(v, v, 0x55), b1)),
                          _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(v, v, 0xaa), b2), _mm_mul_ps(_mm_shuffle_ps(v, v, 0xff), b3)));
    }
    for (i = 0; i < 4; i++) _mm_storeu_ps(out + 4 * i, r[i]);
    return out;
}

float *__stdcall fastVec4(float *out, const float *a, const float *b)
{
    __m128 v = _mm_loadu_ps(a);
    v = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(v, v, 0), _mm_loadu_ps(b)), _mm_mul_ps(_mm_shuffle_ps(v, v, 0x55), _mm_loadu_ps(b + 4))),
                   _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(v, v, 0xaa), _mm_loadu_ps(b + 8)), _mm_mul_ps(_mm_shuffle_ps(v, v, 0xff), _mm_loadu_ps(b + 12))));
    _mm_storeu_ps(out, v);
    return out;
}

/* memset(at, 0, n) for the game's unit grid, which is mostly zero already:
 * looking is cheaper than writing it all back to memory. */
void *__cdecl fastClear(char *at, int c, u32 n)
{
    char *p = at, *end = at + n;
    const __m128i z = _mm_setzero_si128();
    if (c || n < 256) return memset(at, c, n);
    for (; (u32)p & 15; p++) *p = 0;
    for (; end - p >= 64; p += 64) {
        __m128i *v = (__m128i *)p;
        __m128i any = _mm_or_si128(_mm_or_si128(_mm_load_si128(v), _mm_load_si128(v + 1)), _mm_or_si128(_mm_load_si128(v + 2), _mm_load_si128(v + 3)));
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(any, z)) == 0xffff) continue;
        _mm_store_si128(v, z); _mm_store_si128(v + 1, z); _mm_store_si128(v + 2, z); _mm_store_si128(v + 3, z);
    }
    while (p < end) *p++ = 0;
    return at;
}
