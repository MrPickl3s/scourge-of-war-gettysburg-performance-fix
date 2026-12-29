/* Faster versions of three routines in SOWGB.exe's fixed-point math (64-bit
 * numbers with 28 bits after the point). They must return exactly the same
 * bits as the originals, odd rounding included, because the battle and saved
 * games depend on them too. mathtest.c compares them with the game's own code.
 * General registers only, as in the originals: callers may hold x87 values. */
#include "fastmath.h"

typedef unsigned long long u64;
typedef unsigned int u32;

static inline int bits(u64 v)       /* number of significant bits, v != 0 */
{
    u32 h = (u32)(v >> 32);
    return h ? 64 - __builtin_clz(h) : 32 - __builtin_clz((u32)v);
}

/* 27 steps of long division: io[0,1] = remainder, io[2,3] = divisor. Returns
 * the 27 quotient bits and leaves both numbers as they end up. The divisor is halved, dropping its last bit, at each
 * step, which is what the game does instead of doubling the remainder. */
u32 fracBits(u32 *io) __asm__("_fracBits");
__asm__(".text\n.p2align 4\n_fracBits:\n"
    "\tpushl %ebx\n\tpushl %esi\n\tpushl %edi\n\tpushl %ebp\n"
    "\tmovl 20(%esp),%eax\n"
    "\tmovl (%eax),%esi\n\tmovl 4(%eax),%edi\n\tmovl 8(%eax),%ebx\n\tmovl 12(%eax),%ebp\n"
    "\tmovl $1,%ecx\n"
    ".p2align 4\n1:\n"
    "\tshrdl $1,%ebp,%ebx\n\tshrl $1,%ebp\n"
    "\tmovl %esi,%eax\n\tmovl %edi,%edx\n"
    "\tsubl %ebx,%eax\n\tsbbl %ebp,%edx\n"
    "\tcmovael %eax,%esi\n\tcmovael %edx,%edi\n"
    "\tcmc\n\tadcl %ecx,%ecx\n"
    "\ttestl $0x8000000,%ecx\n\tjz 1b\n"
    "\tmovl 20(%esp),%eax\n\tmovl %esi,(%eax)\n\tmovl %edi,4(%eax)\n\tmovl %ebx,8(%eax)\n\tmovl %ebp,12(%eax)\n"
    "\tleal -0x8000000(%ecx),%eax\n"
    "\tpopl %ebp\n\tpopl %edi\n\tpopl %esi\n\tpopl %ebx\n\tret\n");

/* the game's own method, with the runs of halving done in one go */
static u64 divSmall(u64 a, u64 b)
{
    u64 r, q = 0, bit;
    int n = 28, k;
    if (a > b) {
        while (b < a >> 1) { b <<= 1; n++; }
        q = bit = n < 64 ? 1ull << n : 0;
        r = a - b;
    } else {
        r = a;
        bit = 1ull << n;
    }
    while (r && b && n) {
        k = bits(b) - bits(r);
        if (k < 0) k = 0;
        if (k > n) k = n;
        if (k < n && b >> k > r) k++;
        b >>= k;
        bit >>= k;
        n -= k;
        r -= b;
        q += bit;
    }
    return q;
}

static u64 divMag(u64 a, u64 b)
{
    u64 a0 = a, b0 = b;
    u32 bh = (u32)(b >> 32), bl = (u32)b;
    u64 q;
    union { u64 v[2]; u32 w[4]; } x;
    if (!(bl & 0xfffffff) && !(bh >> 28)) {         /* whole number: ordinary division */
        u32 d = bh << 4 | bl >> 28, hi = (u32)(a >> 32), qh = 0, ql, r;
        if (hi >= d) { qh = hi / d; hi %= d; }
        __asm__("divl %4" : "=a"(ql), "=d"(r) : "0"((u32)a), "1"(hi), "r"(d) : "cc");
        return ((u64)qh << 32 | ql) | (r != 0);
    }
    if (b < 0x10000000 || b >> 62 || a >> 62) return divSmall(a, b);
    q = 0;
    if (a >= b) { q = a / b; a -= q * b; }
    if (g_avx2 && !(b >> 60)) {
        int d = fracAvx2(a, b, &bh);
        if (d >= 0) return (q << 28) + ((u32)d << 1 | bh);
    }
    x.v[0] = a;
    x.v[1] = b;
    bl = fracBits(x.w) << 1;
    /* When a halved divisor goes in exactly twice, the game counts it twice and
     * stops. fracBits can't do that, but it leaves a remainder that is not
     * smaller than the divisor, now and for every later step. */
    if (x.v[0] >= x.v[1]) return divSmall(a0, b0);
    return (q << 28) + (bl | ((x.w[0] | x.w[1]) != 0));
}

i64 *THISCALL fastDiv(i64 *self, const i64 *by)
{
    i64 a = *self, b = *by;
    u64 q;
    if (!b) { *self = 0x7fffffffffffffffll; return self; }
    q = divMag(a < 0 ? -(u64)a : (u64)a, b < 0 ? -(u64)b : (u64)b);
    *self = (a ^ b) < 0 ? -q : q;
    return self;
}

i64 *THISCALL fastMul(i64 *self, const i64 *by)
{
    i64 a = *self, b = *by;
    u64 x = a < 0 ? -(u64)a : (u64)a, y = b < 0 ? -(u64)b : (u64)b, q;
    u32 xl = (u32)x, xh = (u32)(x >> 32), yl = (u32)y, yh = (u32)(y >> 32);
    q = ((u64)xl * yl >> 28) + (((u64)xh * yl + (u64)xl * yh + ((u64)(xh * yh) << 32)) << 4);
    *self = (a ^ b) < 0 ? -q : q;
    return self;
}

/* Square root to within a step or two. Uses two SSE registers, which no caller
 * may rely on, and leaves the x87 ones alone. v < 2^62 */
static inline u32 rootGuess(u64 v)
{
    static const double two32 = 4294967296.0, half52 = 4503599627370496.0;
    u32 lo[2] = { (u32)v, 0x43300000 }, w;          /* the double 2^52 + low half */
    __asm__("cvtsi2sdl %1,%%xmm0\n\tmulsd %2,%%xmm0\n\tmovsd %3,%%xmm1\n\tsubsd %4,%%xmm1\n\t"
            "addsd %%xmm1,%%xmm0\n\tsqrtsd %%xmm0,%%xmm0\n\tcvttsd2sil %%xmm0,%0"
            : "=r"(w) : "r"((u32)(v >> 32)), "m"(two32), "m"(lo), "m"(half52));
    return w;
}

i64 *THISCALL fastSqrt(const i64 *self, i64 *out)
{
    u64 rem = *self, r, A, R, s;
    int n = 45, k;
    if (*self <= -0x10000000ll) return 0;           /* caller uses the original */
    if (!rem) { *out = 0x2000; return out; }        /* what the game gives for 0 */
    if (rem >> 62) {
        k = (64 - bits(rem)) / 2;                   /* 2^62 is quartered until it fits */
        n -= k;
        r = 1ull << n;
        rem -= 1ull << (62 - 2 * k);
        n--;
    } else {
        /* Down to bit 14 the game's digits are those of the exact root. */
        u32 w = rootGuess(rem);
        while ((u64)w * w > rem) w--;
        while ((u64)(w + 1) * (w + 1) <= rem) w++;
        rem -= (u64)w * w;
        r = (u64)w << 14;
        if (w >= 4096 && !(w >> 30)) {
            /* The other 14 digits don't change what is subtracted: it is w
             * halved at each step, dropping its last bit. Digit 0 is looked at
             * only if digit 1 was 0, and is rounded to nearest. */
            u32 m = (u32)rem, q = 0, sign = 0;
            for (k = 0; k < 13; k++) {
                u32 t = m - (w >> k);
                sign = (int)t >> 31;
                m = t + ((w >> k) & sign);
                q = q * 2 + 1 + sign;
            }
            q *= 2;
            if (sign && m && m * 2 > w >> 13) q++;
            *out = r | q;
            return out;
        }
        n = 13;
    }
    while (rem && n) {
        A = 2 * n - 28 >= 0 ? 1ull << (2 * n - 28) : 0;
        R = n > 27 ? r << (n - 27) : r >> (27 - n);
        k = R ? bits(R) - bits(rem) : 0;
        if (k > 0) {
            if (k > n) k = n;
            R >>= k;
            A = 2 * k < 64 ? A >> 2 * k : 0;
            n -= k;
        }
        while (n && A + R > rem) { A >>= 2; R >>= 1; n--; }
        s = A + R;
        if (rem * 2 > s) {
            r += 1ull << n;
            rem -= s;
            if (n) n--;
        }
    }
    *out = r;
    return out;
}
