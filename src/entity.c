/* PREntity::Transform for the kind of entity the trees are: one flat picture
 * turned to the camera, no parts, no lights of its own. Works out in one go
 * what the original does through a dozen matrix calls and copies, and leaves
 * the same results in the same places. Anything else is left to the original. */
#include <string.h>
#include <math.h>
#include <xmmintrin.h>
#include <emmintrin.h>
#include "fastmath.h"

#define F(p, o) (*(float *)((char *)(p) + (o)))
#define I(p, o) (*(int *)((char *)(p) + (o)))
#define P(p, o) (*(char **)((char *)(p) + (o)))
#define PR(a)   ((char *)(a))           /* PowerRender's own data; it always sits at 10000000 here */

typedef struct M4 { __m128 r[4]; } M4;

static inline M4 load(const void *p)
{
    const float *f = p;
    M4 m = { { _mm_loadu_ps(f), _mm_loadu_ps(f + 4), _mm_loadu_ps(f + 8), _mm_loadu_ps(f + 12) } };
    return m;
}
static inline void store(void *p, const M4 *m)
{
    int i;
    for (i = 0; i < 4; i++) _mm_storeu_ps((float *)p + 4 * i, m->r[i]);
}
#define ALL(v, n) _mm_shuffle_ps(v, v, (n) * 0x55)
static inline __m128 apply(__m128 v, const M4 *m)
{
    return _mm_add_ps(_mm_add_ps(_mm_mul_ps(ALL(v, 0), m->r[0]), _mm_mul_ps(ALL(v, 1), m->r[1])),
                      _mm_add_ps(_mm_mul_ps(ALL(v, 2), m->r[2]), _mm_mul_ps(ALL(v, 3), m->r[3])));
}
static inline M4 times(const M4 *a, const M4 *b)
{
    M4 m;
    int i;
    for (i = 0; i < 4; i++) m.r[i] = apply(a->r[i], b);
    return m;
}

int THISCALL fastEntity(char *e)
{
    static float lastAngle = 1e30f, cosA, sinA;
    char *obj, *seg, *tr, *cam, *view, *vd, *vx;
    unsigned *flag, limit;
    M4 rot, world, m, turn, move, t;
    __m128 pos, row;
    float cx, cy, cz, angle, a, b, sphere[5];
    int i, idx;

    if ((I(e, 0x128) & 0x3004) != 0x1000) return 0;
    obj = P(e, 0x178);
    if (P(obj, 0x20) - P(obj, 0x1c) != 4) return 0;
    seg = *(char **)P(obj, 0x1c);
    if (!seg || P(seg, 0x190) || P(seg, 0x12c) || ((P(seg, 0x1b4) - P(seg, 0x1b0)) & ~3)) return 0;
    if ((I(seg, 0x134) & 0x182) != 0x100 || !P(e, 4) || (*P(e, 4) & ~0x20) == 'W') return 0;

    /* scale, turn, move */
    rot = load(e + 0x4c);
    pos = _mm_set_ps(0, F(e, 0x30), F(e, 0x2c), F(e, 0x28));
    for (i = 0; i < 4; i++) {
        row = rot.r[i];
        if (i < 3) row = _mm_mul_ps(row, _mm_set1_ps(F(e, 0x34 + 4 * i)));
        world.r[i] = _mm_add_ps(row, _mm_mul_ps(ALL(row, 3), pos));
    }
    I(e, 0x120) = 0;
    I(e, 0x128) &= ~0x1000;
    store(e + 0x12c, &world);

    idx = I(seg, 0x1c4);
    tr = P(e, 0x174) + idx * 0xf4;
    flag = (unsigned *)P(e, 0x16c) + idx;
    store(tr + 0xa8, &rot);
    t = load(PR(0x10259e51));
    m = times(&t, &world);
    t = load(PR(0x10259e91));
    m = times(&m, &t);
    t = load(tr + 0x24);
    pos = _mm_set_ps(0, F(tr, 8), F(tr, 4), F(tr, 0));
    for (i = 0; i < 4; i++) move.r[i] = _mm_add_ps(t.r[i], _mm_mul_ps(ALL(t.r[i], 3), pos));
    m = times(&move, &m);
    store(tr + 0x68, &m);

    cam = P(PR(0x10259fa9), 0);
    {
        Matrix by;
        store(by.f, &m);
        fastSphere((const float *)(seg + 0x104), by, sphere);
    }
    memcpy(seg + 0x118, sphere, sizeof sphere);
    if (!fastContains((const float *)(cam + 0x140), sphere)) { *flag &= ~0x40u; return 1; }

    I(e, 0x120) = 1;
    *flag |= 0x40;
    t = load(PR(0x10259fad));
    m = times(&m, &t);
    vx = P(seg, 0x208);
    vd = P(seg, 0x204);
    row = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_set1_ps(F(vx, 0)), m.r[0]), _mm_mul_ps(_mm_set1_ps(F(vx, 4)), m.r[1])),
                     _mm_add_ps(_mm_mul_ps(_mm_set1_ps(F(vx, 8)), m.r[2]), m.r[3]));
    cx = F(vd, 0x30) = _mm_cvtss_f32(row);
    cy = F(vd, 0x38) = _mm_cvtss_f32(ALL(row, 1));
    cz = F(vd, 8) = _mm_cvtss_f32(ALL(row, 2));
    for (i = 0; i < 8; i++) {
        const float *c = (const float *)(seg + 12 * i);
        _mm_storeu_ps((float *)(seg + 0x84 + 16 * i),
                      _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_set1_ps(c[0]), m.r[0]), _mm_mul_ps(_mm_set1_ps(c[1]), m.r[1])),
                                 _mm_add_ps(_mm_mul_ps(_mm_set1_ps(c[2]), m.r[2]), m.r[3])));
    }

    angle = F(cam, 0xec) - F(PR(0x10259f5d), 0) + F(tr, 0x20);
    if (angle != lastAngle) {
        /* degrees; the constants are the ones the original uses */
        angle = (float)(angle * *(double *)PR(0x1018c938) / *(double *)PR(0x1018cc00));
        cosA = cosf(angle);
        sinA = sinf(angle);
        lastAngle = F(cam, 0xec) - F(PR(0x10259f5d), 0) + F(tr, 0x20);
    }
    t = load(PR(0x1025a02d));
    a = F(e, 0x34);
    b = F(e, 0x38);
    turn.r[0] = apply(_mm_set_ps(0, 0, sinA * b, cosA * a), &t);
    turn.r[1] = apply(_mm_set_ps(0, 0, cosA * b, -sinA * a), &t);
    view = P(PR(0x10257025), 0);
    limit = I(cam, 0x3c);
    for (i = 1; i <= 4; i++) {
        float x = F(vx, 0x28 * i), y = F(vx, 0x28 * i + 4), z1, sx, sy;
        char *v = vd + 0x3c * i;
        int clip = 0, iz, k;
        row = _mm_add_ps(_mm_mul_ps(_mm_set1_ps(x), turn.r[0]), _mm_mul_ps(_mm_set1_ps(y), turn.r[1]));
        x = F(v, 0x30) = _mm_cvtss_f32(row) + cx;
        y = F(v, 0x38) = _mm_cvtss_f32(ALL(row, 1)) + cy;
        F(v, 8) = cz;
        *(short *)(v + 0x18) = (short)0xfbff;
        if (F(cam, 0x50) > cz) { *(short *)(v + 0x1a) = 0x20; continue; }
        z1 = 1.0f / cz;
        iz = I(v, 8);
        k = I(v, 0x30);
        if (iz < (k & 0x7fffffff)) clip = k < 0 ? 1 : 2;
        clip <<= 2;
        k = I(v, 0x38);
        if (iz < (k & 0x7fffffff)) clip += k < 0 ? 1 : 2;
        clip <<= 1;
        if ((int)limit < iz) clip++;
        *(short *)(v + 0x1a) = (short)clip;
        F(v, 0x20) = F(v, 0x2c) = z1;
        if (clip) continue;
        sx = z1 * x * F(view, 0x20) + F(view, 8);
        sy = F(view, 0xc) - z1 * y * F(view, 0x24);
        if ((float)I(view, 0x14) > sx) sx = (float)I(view, 0x14);
        else if ((float)I(view, 0) < sx) sx = (float)I(view, 0);
        if ((float)I(view, 0x18) > sy) sy = (float)I(view, 0x18);
        else if ((float)I(view, 4) < sy) sy = (float)I(view, 4);
        F(v, 0) = sx;
        F(v, 4) = sy;
    }
    return 1;
}
