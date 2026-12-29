/* Drawing one tree: the game's routine at 53b30, which finds the picture for
 * this angle, sets its size and place, and hands it to PowerRender. The game
 * works it out in 64-bit whole numbers with long divisions; ordinary numbers do
 * here, since the result is only drawn. Anything out of the ordinary (pieces
 * that follow the ground, fading, tints) goes to the game's own routine, before
 * anything has been changed. */
#include <xmmintrin.h>
#include <emmintrin.h>
#include "fastmath.h"

#define F(p, o) (*(float *)((char *)(p) + (o)))
#define I(p, o) (*(int *)((char *)(p) + (o)))
#define S(p, o) (*(short *)((char *)(p) + (o)))
#define B(p, o) (*(unsigned char *)((char *)(p) + (o)))
#define P(p, o) (*(char **)((char *)(p) + (o)))
#define L(p, o) (*(i64 *)((char *)(p) + (o)))
#define EXE(o)  (g_exeBase + (o))
#define ENTITY_TABLE 0x1018b868u        /* PREntity's methods; PowerRender always sits at 10000000 here */

typedef float (THISCALL *TreeDraw)(char *, int, i64, i64, int, int, float, int, float, float, int);
char *g_exeBase;
unsigned g_treesFast, g_treesGame;

static const double one28 = 268435456.0, per28 = 1.0 / 268435456.0;

/* numbers here are far below 2^52, where this is exact */
static inline double num(i64 v)
{
    const __m128i bias = _mm_set_epi32(0, 0, 0x43380000, 0);
    /* in two halves: the game has often only just stored them that way */
    __m128i x = _mm_add_epi64(_mm_unpacklo_epi32(_mm_cvtsi32_si128((int)v), _mm_cvtsi32_si128((int)(v >> 32))), bias);
    return _mm_cvtsd_f64(_mm_sub_sd(_mm_castsi128_pd(x), _mm_castsi128_pd(bias)));
}
static inline double root(double v) { return _mm_cvtsd_f64(_mm_sqrt_sd(_mm_setzero_pd(), _mm_set_sd(v))); }

/* the four corners' places in the picture sheet, and the size */
static inline void picture(char *sheet, char *seg, int u, int v)
{
    const char *tex = P(sheet, 0);
    char *face = P(seg, 0x130), *vx = P(seg, 0x208);
    int iw = I(sheet, 0x14), ih = I(sheet, 0x18);
    float w = (float)iw, h = (float)ih, tw = 1.0f / (float)I(tex, 0x50), th = 1.0f / (float)I(tex, 0x2c);
    float a0 = ((float)u + 0.5f) * tw, a1 = ((float)v + 0.5f) * th;
    float b0 = ((float)(u + iw) - 0.5f) * tw, b1 = ((float)(v + ih) - 0.5f) * th;
    if (a0 > 1 || a1 > 1 || b0 > 1 || b1 > 1) { a0 -= 1; a1 -= 1; b0 -= 1; b1 -= 1; }
    B(sheet, 0x25) = 1;
    F(face, 0x14) = b0; F(face, 0x18) = a0; F(face, 0x1c) = b0;
    F(face, 0x20) = b1; F(face, 0x24) = b1; F(face, 0x28) = a1;
    F(face, 0x67) = b0; F(face, 0x6b) = a0; F(face, 0x6f) = a0;
    F(face, 0x73) = a1; F(face, 0x77) = b1; F(face, 0x7b) = a1;
    F(vx, 0x28) = -w; F(vx, 0x2c) = -h; F(vx, 0x30) = 0;
    F(vx, 0x50) = w;  F(vx, 0x54) = -h; F(vx, 0x58) = 0;
    F(vx, 0x78) = w;  F(vx, 0x7c) = h;  F(vx, 0x80) = 0;
    F(vx, 0xa0) = -w; F(vx, 0xa4) = h;  F(vx, 0xa8) = 0;
}

/* Draws one tree at X, Z; returns 0, with nothing changed, if it is not a plain one. */
static int plainTree(char *kind, int angle, double X, double Z, int ground, int always, int alpha, float *height)
{
    float y = *height;
    char *cam, *set, *sheet, *e, *mat, *obj, *seg;
    const int *desc, *off;
    double dx, dz, far2, k;
    float scale;
    if (!(B(kind, 0x50) & 2) || y == -1.0f || (alpha & 0xff) < 0xfe ||
        ((ground & 0xff) && !I(EXE(0x1736cc), 0)) || !(e = P(kind, 0x8c)) || (unsigned)I(e, 0) != ENTITY_TABLE) return 0;
    cam = P(P(EXE(0x1921a8), 0), 0x823d7);
    dx = (X - F(cam, 0x84)) / 30.0;
    dz = (Z - F(cam, 0x8c)) / 30.0;
    far2 = (dx * dx + dz * dz) * one28;
    if (!(far2 < 1e18) || L(EXE(0x17b770), 0) != 0x1e0000000ll) return 0;
    if (!(always & 0xff) && far2 > num(L(EXE(0x192210), 0)) && far2 < num(L(EXE(0x1921f8), 0))) return 0;     /* fading */
    set = P(kind, 0x78);
    sheet = P(P(set, 0x30), 4 * *(short *)(P(set, 0x20) + 2 * (angle + S(kind, 0x30))));
    if (!B(sheet, 0x24)) return 0;

    g_treesFast++;
    I(EXE(0x181a68), 0)++;
    B(EXE(0x181920), 0) = 0;
    *height = y += F(kind, 0x60);
    if (!(always & 0xff) && far2 < num(L(EXE(0x192208), 0))) return 1;
    angle += S(kind, 0x30);

    I(e, 0x178) = I(sheet, 0x38);
    obj = P(e, 0x178);
    seg = *(char **)P(obj, 0x1c);
    desc = (const int *)(P(set, 0) + 16 * angle);
    I(sheet, 0x14) = desc[2];
    I(sheet, 0x18) = desc[3];
    picture(sheet, seg, desc[0], desc[1]);

    /* step sideways, seen from the camera, by the picture's own offset */
    dx = X - num(L(EXE(0x192290), 0)) * per28;
    dz = Z - num(L(EXE(0x192298), 0)) * per28;
    scale = F(kind, 0x58);
    off = (const int *)P(set, 0x10) + 2 * angle;
    k = dx * dx + dz * dz;
    if (k > 0) {
        k = off[0] * (scale != 0 ? (double)scale : 1.0) / root(k);
        X += k * dz;
        Z -= k * dx;
    }
    y += scale != 0 ? off[1] * scale : off[1];
    *height = y;
    mat = P(sheet, 4);
    if (scale != 0) F(e, 0x34) = F(e, 0x38) = F(e, 0x3c) = scale;
    F(e, 0x28) = (float)X;
    F(e, 0x2c) = y;
    F(e, 0x30) = (float)Z;
    I(e, 0x128) |= 0x1000;
    if (!(always & 0xff) && far2 >= num(L(EXE(0x1921f8), 0))) {
        if ((alpha & 0xff) != 0xff) { I(mat, 0x3c) = 0x28; F(mat, 0xa0) = (float)(alpha & 0xff); }
        return 1;
    }
    I(mat, 0x3c) = 0x28;
    F(mat, 0xa0) = 255.0f;

    {   /* room for the triangles of the next few trees */
        const char *room = *(char *const *)0x10259ed1 + (*(const int *)0x10259edd + 6) * 0x178;
        int i;
        for (i = 0; i < 2 * 0x178; i += 64) _mm_prefetch(room + i, _MM_HINT_T0);
    }
    ((void (THISCALL *)(char *))0x10022720)(e);
    if (I(e, 0x120)) {
        ((void (THISCALL *)(char *))0x10021570)(e);
        if (I(e, 0x1d0)) { I(EXE(0x181a64), 0)++; B(EXE(0x181920), 0) = 1; }
    }
    return 1;
}

float THISCALL fastTree(char *kind, int angle, i64 x, i64 z, int ground, int always, float size, int alpha,
                        float rise, float y, int flat)
{
    float height = y;
    if (size == 0 && plainTree(kind, angle, num(x) * per28, num(z) * per28, ground, always, alpha, &height)) return height;
    g_treesGame++;
    return ((TreeDraw)EXE(0x53b30))(kind, angle, x, z, ground, always, size, alpha, rise, y, flat);
}

/* What the game's tree loop does with a tree that is in view (5c578 to 5c7d6),
 * for trees that stand still and have no special marks. X, Z is where it shows,
 * "from" the camera as the loop holds it. */
int loopPlain(const char *t)
{
    const char *kind = P(t, 0x28);
    return !(B(t, 1) & 5) && !(I(kind, 0x54) && S(kind, 0x4a) >= 2);
}

void loopTree(char *t, double X, double Z, const i64 *from)
{
    char *kind = P(t, 0x28);
    double dx = (X - num(from[0]) * per28) / 30.0, dz = (Z - num(from[1]) * per28) / 30.0, d = dx * dx + dz * dz;
    int mode = I(EXE(0x192630), 0), marks = B(t, 1), angle = 0;
    float height = F(t, 0x20);
    B(t, 0) = 0;
    if (S(kind, 0x4c) != 1) {
        i64 at[2] = { (i64)(X * one28), (i64)(Z * one28) };
        angle = ((int (THISCALL *)(char *, i64 *, int))EXE(0xe720))(kind, at, 0);
    }
    if (d * one28 > num(L(EXE(0x192218), 0)) || (mode == 1 && marks & 0x40) || (mode == 2 && marks & 0xc0) ||
        (marks & 0x20 && d > 1000000.0)) return;
    if (plainTree(kind, angle, X, Z, 1, 0, 0xfe, &height)) return;
    g_treesGame++;
    ((TreeDraw)EXE(0x53b30))(kind, angle, (i64)(X * one28), (i64)(Z * one28), 1, 0, 0, 0xfe, 0, F(t, 0x20), 1);
}

/* How far away a tree is, for choosing whether to draw it: ((a - b) / by) squared */
i64 *THISCALL fastFar(const i64 *a, i64 *out, const i64 *b, const i64 *by)
{
    double d = 1.0 / num(*by), x = num(a[0] - b[0]) * d, z = num(a[1] - b[1]) * d, most = num(L(EXE(0x17b958), 0)) * per28;
    if (x > most || x < -most || z > most || z < -most) { *out = 0x7fffffffffffffffll; return out; }
    x = (x * x + z * z) * one28;
    {   /* to a whole number, by way of the bits: under 2^52 this is exact */
        __m128i v = _mm_castpd_si128(_mm_set_sd(x + 6755399441055744.0));
        if (x >= 2.0e15) *out = (i64)x;
        else _mm_storel_epi64((__m128i *)out, _mm_sub_epi64(v, _mm_set_epi32(0, 0, 0x43380000, 0)));
    }
    return out;
}

/* PREntity::SetSegmentLighting: where each light is, as this piece sees it */
void THISCALL fastLight(char *e, char *seg, char *tr)
{
    char **l = *(char ***)0x10259eed, **end = *(char ***)0x10259ef1;
    __m128 at = _mm_add_ps(_mm_loadu_ps((float *)(e + 0x28)), _mm_loadu_ps((float *)tr)), d, q;
    __m128 c0 = _mm_loadu_ps((float *)(tr + 0x68)), c1 = _mm_loadu_ps((float *)(tr + 0x78)), c2 = _mm_loadu_ps((float *)(tr + 0x88)),
           c3 = _mm_setzero_ps();
    float len;
    (void)seg;
    _MM_TRANSPOSE4_PS(c0, c1, c2, c3);
    for (; l < end; l++) {
        char *p = *l;
        if (!B(p, 0x44)) continue;
        if (I(p, 0) == 0) d = _mm_sub_ps(_mm_loadu_ps((float *)(p + 4)), at);
        else if (I(p, 0) == 3) d = _mm_loadu_ps((float *)(p + 0x28));
        else continue;
        d = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(d, d, 0), c0), _mm_mul_ps(_mm_shuffle_ps(d, d, 0x55), c1)),
                       _mm_mul_ps(_mm_shuffle_ps(d, d, 0xaa), c2));
        q = _mm_mul_ps(d, d);
        len = _mm_cvtss_f32(q) + _mm_cvtss_f32(_mm_shuffle_ps(q, q, 0x55)) + _mm_cvtss_f32(_mm_shuffle_ps(q, q, 0xaa));
        if (!(len > 0)) continue;
        len = _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(len)));
        F(p, 0x40) = len;
        d = _mm_mul_ps(d, _mm_set1_ps(1.0f / len));
        _mm_storel_pi((__m64 *)(p + 0x34), d);
        _mm_store_ss((float *)(p + 0x3c), _mm_movehl_ps(d, d));
    }
}
