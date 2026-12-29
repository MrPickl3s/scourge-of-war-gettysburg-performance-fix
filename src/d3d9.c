/* Speed-up for Scourge of War: Gettysburg (d3d9.dll stand-in, 32-bit).
 *
 * Passes everything through to the real Windows d3d9.dll and:
 *   - speeds up the tree drawing: replaces the game's slow 64-bit divide,
 *     multiply and square root (same answers, see fastmath.c) and fetches the
 *     next trees from memory early; sorts see-through triangles faster
 *   - keeps the speed-up on; with a file called SOW_compare.txt beside this
 *     DLL, it swaps between off and on every 5 seconds in battle instead
 *   - writes SOW_timing.csv once a second: where each frame's time goes
 *   - (the soldier buffer fix of version 5 is still here but switched off:
 *     it saved only about 1 ms a frame)
 *   - after a crash in battle, does one thing less at the next start
 *     (SOW_step.txt; delete that file to switch everything back on)
 *
 * No game file is modified. PowerRender6_8.dll is patched in memory only, and
 * only if it is the exact build this was written for.
 */
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include "fastmath.h"

#define PR_STAMP       0x5161f292u  /* PowerRender6_8.dll link time */
#define RVA_CALL_NEW   0x000b9660u  /* in DrawWorld: call NewFrame, near its start */
#define RVA_NEW        0x0001d6c0u
#define RVA_CALL_END   0x000b97bdu  /* in DrawWorld: call RenderFrame, its last work */
#define RVA_END        0x0001c000u
#define RVA_CALL_QUEUE 0x000b933au  /* call RenderEntityQueues */
#define RVA_QUEUE      0x000ba3e0u
#define RVA_CALL_SPR   0x000ba484u  /* call CNorbRend::Render */
#define RVA_SPR        0x000befa0u
#define RVA_INSTANCE   0x00329474u  /* CNorbRend *m_instance */
#define SPR_BYTES      0x30000u     /* size of the game's sprite buffer */
#define SPR_FVF        0x1c4u
#define SWAP_SECONDS   5
#define SOLDIER_FIX    0
#define RING_BYTES     (SPR_BYTES * 16)
#define SPR_STRIDE     32u

static HMODULE g_real, g_self;
static FILE *g_log;
static i64 g_freq;
static BYTE *g_pr;                  /* PowerRender base, NULL if not hooked */

static IDirect3DDevice9 *g_dev;
/* Once a battle starts Windows puts its own entries back into the device's
 * method table, so hooks there are lost. The calls PowerRender makes are
 * redirected in its own code instead. Only CreateDevice, which is called
 * before that, is hooked in a table. */
static void **g_d3dTab, *g_d3dOrig[17];
static IDirect3DVertexBuffer9 *g_gameVB, *g_ring;
static int g_ringFail, g_mode, g_pending;
static UINT g_off, g_lockOff;
static volatile int g_phase;        /* 0 outside drawing, 1 drawing, 2 soldiers, 3 present */
static int g_level;                 /* 0 everything, 1 no speed-up, 2 nothing */

/* totals since the last log line, in clock ticks */
static i64 t_world, t_queue, t_lock, t_draw, t_present, t_worldAt;
static LONG n_batches, n_frames;
static i64 g_lastLog, g_start, g_lastSwap;
static int g_sawSprites, g_treesReady, g_compare;
extern int g_pipeOwed __asm__("_g_pipeOwed");
void pipeFlush(void) __asm__("_pipeFlush");
extern int g_fast;

static i64 now(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

static void note(const char *s)
{
    if (g_log) { fprintf(g_log, "# %s\n", s); fflush(g_log); }
}

/* ---- sprite buffer ---------------------------------------------------- */

static void ringCreate(void)
{
    HRESULT hr;
    if (!SOLDIER_FIX || g_ring || g_ringFail || g_level > 0 || !g_dev || !g_gameVB) return;
    hr = IDirect3DDevice9_CreateVertexBuffer(g_dev, RING_BYTES, D3DUSAGE_WRITEONLY | D3DUSAGE_DYNAMIC,
                                             SPR_FVF, D3DPOOL_DEFAULT, &g_ring, NULL);
    if (FAILED(hr)) { g_ring = NULL; g_ringFail = 1; note("could not make the new sprite buffer"); return; }
    g_off = 0;
    note("new sprite buffer ready");
}

static void ringFree(void)
{
    IDirect3DVertexBuffer9 *r = g_ring, *bound = NULL;
    UINT o, s;
    if (!r) return;
    g_ring = NULL;
    g_mode = g_pending = 0;
    if (SUCCEEDED(IDirect3DDevice9_GetStreamSource(g_dev, 0, &bound, &o, &s)) && bound) {
        if (bound == r) IDirect3DDevice9_SetStreamSource(g_dev, 0, NULL, 0, 0);
        IDirect3DVertexBuffer9_Release(bound);
    }
    IDirect3DVertexBuffer9_Release(r);
}

/* The next three replace the sprite code's own Lock, Unlock and DrawPrimitive.
 * With the fix on, each batch goes into the next free part of the new buffer,
 * so the processor never waits for a part the card is still reading. */
static HRESULT WINAPI sprLock(IDirect3DVertexBuffer9 *vb, UINT o, UINT n, void **p, DWORD f)
{
    i64 a = now();
    HRESULT hr;
    if (vb == g_ring) {
        f = D3DLOCK_NOOVERWRITE;
        if (g_off == 0 || g_off + SPR_BYTES > RING_BYTES) { g_off = 0; f = D3DLOCK_DISCARD; }
        o = g_lockOff = g_off;
        n = SPR_BYTES;
    }
    hr = IDirect3DVertexBuffer9_Lock(vb, o, n, p, f);
    if (FAILED(hr) && vb == g_ring) g_ringFail = 1;
    t_lock += now() - a;
    return hr;
}

static HRESULT WINAPI sprUnlock(IDirect3DVertexBuffer9 *vb)
{
    i64 a = now();
    HRESULT hr = IDirect3DVertexBuffer9_Unlock(vb);
    g_pending = vb == g_ring;
    t_lock += now() - a;
    return hr;
}

static HRESULT WINAPI sprDraw(IDirect3DDevice9 *dev, D3DPRIMITIVETYPE ty, UINT start, UINT prims)
{
    i64 a = now();
    HRESULT hr;
    int ours = g_pending;
    g_pending = 0;
    if (ours) start = g_lockOff / SPR_STRIDE;
    hr = IDirect3DDevice9_DrawPrimitive(dev, ty, start, prims);
    if (ours) {
        g_off = g_lockOff + prims * 3 * SPR_STRIDE;
        if (FAILED(hr) && !g_ringFail) { g_ringFail = 1; note("new sprite buffer refused, back to original"); }
    }
    n_batches++;
    t_draw += now() - a;
    return hr;
}

/* ---- PowerRender hooks ------------------------------------------------ */

static i64 g_battleAt;
static void saveStep(char c);
static void (THISCALL *realQueue)(void *);
static void (THISCALL *realNew)(void *);
static void (THISCALL *realEnd)(void *);
void *realSprite __asm__("_realSprite");
LONG g_sprCount __asm__("_g_sprCount");

/* counts one soldier/tree and carries on, touching no registers */
void spriteThunk(void) __asm__("_spriteThunk");
__asm__(".text\n_spriteThunk:\n\tincl _g_sprCount\n\tjmp *_realSprite\n");

static void hookTrees(void);

/* Writes each stage to the log the first time it is reached, so a crash can be
 * placed between two of them. */
#define FIRST(text) do { static int seen; if (!seen) { seen = 1; note(text); } } while (0)

/* The fix: while soldiers are drawn, the game's sprite buffer is swapped for a
 * real Windows buffer of the same size that allows the "discard" locking the
 * game asks for. Everything else in the game's drawing code is unchanged. */
static void THISCALL hookQueue(void *self)
{
    BYTE *inst = *(BYTE **)(g_pr + RVA_INSTANCE);
    IDirect3DVertexBuffer9 **slot = inst ? (IDirect3DVertexBuffer9 **)(inst + 0x20) : NULL;
    int swapped = 0;
    i64 a;
    if (!g_gameVB && slot && *slot) { g_gameVB = *slot; note("found the sprite buffer"); }
    FIRST("first soldiers: start");
    if (g_mode) FIRST("first soldiers with the fix: start");
    a = now();
    if (g_mode && g_ring && !g_ringFail && slot && *slot == g_gameVB) { *slot = g_ring; swapped = 1; }
    g_phase = 2;
    realQueue(self);
    g_phase = 1;
    g_pending = 0;
    if (swapped) *slot = g_gameVB;
    t_queue += now() - a;
    FIRST("first soldiers: done");
    if (swapped) FIRST("first soldiers with the fix: done");
}

static void THISCALL hookNew(void *self)
{
    if (g_pipeOwed) pipeFlush();
    FIRST("first battle frame: start");
    if (g_battleAt == 0) { g_battleAt = now(); saveStep('R'); }
    hookTrees();
    g_treeHits = g_treeSkips = 0;
    g_treeAt = 0;
    if (!g_compare) g_fast = g_mode = g_treesReady;
    g_phase = 1;
    t_worldAt = now();
    realNew(self);
}

static void THISCALL hookEnd(void *self)
{
    realEnd(self);
    if (t_worldAt) {
        i64 d = now() - t_worldAt;
        t_world += d;
    }
    t_worldAt = 0;
    g_phase = 0;
    FIRST("first battle frame: done");
}

static BOOL patchCall(BYTE *at, BYTE *expect, void *to)
{
    DWORD old;
    if (at[0] != 0xe8 || at + 5 + *(LONG *)(at + 1) != expect) return FALSE;
    if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old)) return FALSE;
    *(LONG *)(at + 1) = (BYTE *)to - (at + 5);
    VirtualProtect(at, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 5);
    return TRUE;
}

static HRESULT WINAPI prPresent(IDirect3DDevice9 *, const RECT *, const RECT *, HWND, const RGNDATA *);
static HRESULT WINAPI prReset(IDirect3DDevice9 *, D3DPRESENT_PARAMETERS *);
static ULONG WINAPI prRelease(IDirect3DDevice9 *);

/* PowerRender's calls into Direct3D: "was" is its code, and "now" the same
 * pushes followed by a direct call (e8), padded with nop. */
static const struct { DWORD rva; BYTE n, was[16], keep, now[12]; void *to; } comCalls[] = {
    { 0x1c8a6, 5, { 0x8b,0x41,0x44,0xff,0xd0 }, 0, { 0 }, prPresent },
    { 0x1c8ad, 10, { 0x8b,0x51,0x44,0x6a,0,0x6a,0,0x50,0xff,0xd2 }, 5, { 0x6a,0,0x6a,0,0x50 }, prPresent },
    { 0x1c931, 6, { 0x8b,0x42,0x40,0x51,0xff,0xd0 }, 1, { 0x51 }, prReset },
    { 0x1c796, 6, { 0x8b,0x51,0x08,0x50,0xff,0xd2 }, 1, { 0x50 }, prRelease },
    { 0xbe597, 16, { 0x8b,0x51,0x2c,0x68,0,0x20,0,0,0x53,0x6a,0,0x6a,0,0x50,0xff,0xd2 }, 11,
      { 0x68,0,0x20,0,0,0x53,0x6a,0,0x6a,0,0x50 }, sprLock },
    { 0xbe3de, 6, { 0x8b,0x51,0x30,0x50,0xff,0xd2 }, 1, { 0x50 }, sprUnlock },
    { 0xbe4db, 8, { 0x8b,0x8f,0x44,0x01,0,0,0xff,0xd1 }, 0, { 0 }, sprDraw },
};

static BOOL patchCom(BYTE *m)
{
    unsigned k;
    DWORD old;
    for (k = 0; k < ARRAYSIZE(comCalls); k++)
        if (memcmp(m + comCalls[k].rva, comCalls[k].was, comCalls[k].n)) return FALSE;
    for (k = 0; k < ARRAYSIZE(comCalls); k++) {
        BYTE *at = m + comCalls[k].rva, *c = at + comCalls[k].keep;
        if (!VirtualProtect(at, comCalls[k].n, PAGE_EXECUTE_READWRITE, &old)) return FALSE;
        memset(at, 0x90, comCalls[k].n);
        memcpy(at, comCalls[k].now, comCalls[k].keep);
        c[0] = 0xe8;
        *(LONG *)(c + 1) = (BYTE *)comCalls[k].to - (c + 5);
        VirtualProtect(at, comCalls[k].n, old, &old);
        FlushInstructionCache(GetCurrentProcess(), at, comCalls[k].n);
    }
    return TRUE;
}

/* ---- faster tree drawing ------------------------------------------------- */

static BYTE *g_exe;
int g_fast __asm__("_g_fast");      /* 1 = speed-up on; the thunks below test it */
void *oldDiv __asm__("_oldDiv"), *oldMul __asm__("_oldMul"), *oldSqrt __asm__("_oldSqrt"), *oldInView __asm__("_oldInView"),
     *oldTree __asm__("_oldTree"), *oldFar __asm__("_oldFar");
TreeWorld g_world __asm__("_g_world");
void *oldUnit __asm__("_oldUnit"), *oldEntity __asm__("_oldEntity");
DWORD g_fastEnts __asm__("_g_fastEnts"), g_slowEnts __asm__("_g_slowEnts");
void entityThunk(void) __asm__("_entityThunk");
void unitThunk(void) __asm__("_unitThunk");
void divThunk(void) __asm__("_divThunk"), mulThunk(void) __asm__("_mulThunk");
void sqrtThunk(void) __asm__("_sqrtThunk"), inViewThunk(void) __asm__("_inViewThunk"),
     treeThunk(void) __asm__("_treeThunk"), farThunk(void) __asm__("_farThunk"), benchThunk(void) __asm__("_benchThunk");
/* Each takes the same registers and stack as the routine it stands in for. */
__asm__(".text\n"
    "_divThunk:\n\tcmpl $0,_g_fast\n\tjne _fastDivC\n\tjmp *_oldDiv\n"
    "_mulThunk:\n\tcmpl $0,_g_fast\n\tjne _fastMulC\n\tjmp *_oldMul\n"
    "_sqrtThunk:\n\tcmpl $0,_g_fast\n\tje 1f\n"
    "\tpushl %ecx\n\tpushl 8(%esp)\n\tcall _fastSqrtC\n\tpopl %ecx\n\ttestl %eax,%eax\n\tje 1f\n\tret $4\n"
    "1:\tjmp *_oldSqrt\n"
    /* The tree loop's "is it in view" call. treeStep (trees.c) answers it and
     * passes over trees that are out of view. While this loop runs, _g_inTrees
     * lets restorePipe put off switching Direct3D settings back after every
     * single tree. */
    "_inViewThunk:\n\tcmpl $0,_g_fast\n\tje 2f\n"
    "\tmovl $1,_g_inTrees\n"
    "\tpushl %ecx\n\tleal 12(%esp),%eax\n\tpushl $_g_world\n\tpushl %eax\n\tpushl 16(%esp)\n\tcall _treeStep\n"
    "\tpopl %ecx\n\ttestl %eax,%eax\n\tjs 2f\n\tret $4\n"
    "2:\tjmp *_oldInView\n"
    "_benchThunk:\n\tmovl $0x1024e7cc,%eax\n\tmovl %eax,(%ecx)\n\tmovl %eax,4(%ecx)\n\tmovl %eax,16(%ecx)\n\tmovl %eax,20(%ecx)\n"
    "\tincl %eax\n\tmovl %eax,8(%ecx)\n\tmovl %eax,24(%ecx)\n\tmovl $0,32(%ecx)\n\tmovl %ecx,%eax\n\tret $8\n"
    "_treeThunk:\n\tcmpl $0,_g_fast\n\tjne _fastTree\n\tjmp *_oldTree\n"
    "_farThunk:\n\tcmpl $0,_g_fast\n\tjne _fastFar\n\tjmp *_oldFar\n"
    "_unitThunk:\n\tcmpl $0,_g_fast\n\tje 1f\n\tpushl %ecx\n\tcall _fastUnit\n\tpopl %ecx\n\ttestl %eax,%eax\n\tje 1f\n\tret\n1:\tjmp *_oldUnit\n"
    "_entityThunk:\n\tcmpl $0,_g_fast\n\tje 1f\n\tpushl %ecx\n\tcall _fastEntity\n\tpopl %ecx\n\ttestl %eax,%eax\n\tje 1f\n\tincl _g_fastEnts\n\tret\n1:\tincl _g_slowEnts\n\tjmp *_oldEntity\n"
    /* In place of "mov eax,[5922a4]" just after the loop. */
    "_loopEnd:\n\tmovl $0,_g_inTrees\n\tcmpl $0,_g_pipeOwed\n\tje 1f\n\tcall _pipeFlush\n1:\tmovl 0x5922a4,%eax\n\tret\n"
    /* 64 bytes from esi to edi, as "mov ecx,16 / rep movsd" leaves things; the flags must stay as they are */
    "_copy64:\n\tmovups (%esi),%xmm0\n\tmovups 16(%esi),%xmm1\n\tmovups 32(%esi),%xmm2\n\tmovups 48(%esi),%xmm3\n"
    "\tmovups %xmm0,(%edi)\n\tmovups %xmm1,16(%edi)\n\tmovups %xmm2,32(%edi)\n\tmovups %xmm3,48(%edi)\n"
    "\tleal 64(%esi),%esi\n\tleal 64(%edi),%edi\n\tmovl $0,%ecx\n\tret\n"
    "_copy60:\n\tmovups (%esi),%xmm0\n\tmovups 16(%esi),%xmm1\n\tmovups 32(%esi),%xmm2\n\tmovups 44(%esi),%xmm3\n"
    "\tmovups %xmm0,(%edi)\n\tmovups %xmm1,16(%edi)\n\tmovups %xmm2,32(%edi)\n\tmovups %xmm3,44(%edi)\n"
    "\tleal 60(%esi),%esi\n\tleal 60(%edi),%edi\n\tmovl $0,%ecx\n\tret\n"
    /* Start of PREntity::Render, in place of "mov eax,[current pipeline]"; esi = entity */
    "_readPipe:\n\tcmpl $0,_g_pipeOwed\n\tje 1f\n\tmovl 0x178(%esi),%eax\n\tcmpl $0,0x158(%eax)\n\tje 1f\n\tcall _pipeFlush\n"
    "1:\tmovl 0x10270bb1,%eax\n\tret\n");
extern int g_inTrees __asm__("_g_inTrees");
int g_inTrees, g_pipeOwed;          /* pipeline 1 still has to be switched back on */
void loopEnd(void) __asm__("_loopEnd"), copy64(void) __asm__("_copy64"), copy60(void) __asm__("_copy60"), readPipe(void) __asm__("_readPipe");
void pipeFlush(void) __asm__("_pipeFlush");

/* PowerRender switches from its Direct3D pipeline to its own one before each
 * tree and back after it, each time with several calls into Direct3D. Between
 * two trees nothing is drawn, so one switch back after the last is enough. */
static void (THISCALL *realPipe)(void *, LONG);
static void THISCALL restorePipe(void *self, LONG n)
{
    if (n == 1 && g_inTrees && g_fast) { g_pipeOwed = 1; return; }
    realPipe(self, n);
}

void pipeFlush(void)
{
    if (!g_pipeOwed) return;
    g_pipeOwed = 0;
    realPipe(g_pr + 0x24e9b0, 1);
}

/* Each entity part has its name compared with "water_plane" */
static int (__cdecl *realNameCmp)(const char *, const char *, size_t);
static int __cdecl nameCmp(const char *a, const char *b, size_t n)
{
    return a && ((*a ^ *b) & ~0x20) ? 1 : realNameCmp(a, b, n);
}

static void poke(BYTE *at, const BYTE *b, int n)
{
    DWORD old;
    if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) return;
    memcpy(at, b, n);
    VirtualProtect(at, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, n);
}

static void pokeCall(BYTE *at, void *to)
{
    BYTE b[5] = { 0xe8 };
    *(LONG *)(b + 1) = (BYTE *)to - (at + 5);
    poke(at, b, 5);
}

/* "mov ecx,16 / (set esi) / rep movsd": the processor is slow to start these.
 * They become "(set esi) / call copy64 / nop / nop". */
static const struct { DWORD rva; BYTE n, set[9]; } copies[] = {
    { 0x2287c, 0, { 0 } }, { 0x228e5, 5, { 0xbe,0xad,0x9f,0x25,0x10 } }, { 0x228fe, 0, { 0 } },
    { 0x22907, 7, { 0x8d,0xb4,0x24,0x2c,0x01,0,0 } }, { 0x1ed0b, 7, { 0x8d,0xb4,0x24,0x84,0x02,0,0 } },
    { 0x1ee86, 4, { 0x8d,0x74,0x24,0x7c } }, { 0x1ef08, 7, { 0x8d,0xb4,0x24,0xc0,0,0,0 } },
    { 0x1ef50, 7, { 0x8d,0xb4,0x24,0,0x01,0,0 } }, { 0x1efa6, 9, { 0x8d,0xb4,0x24,0,0x01,0,0,0x6a,0x08 } },
};

static BOOL patchImport(BYTE *m, DWORD rva, const char *name, void *to)
{
    void **at = (void **)(m + rva);
    HMODULE d = GetModuleHandleA("d3dx9_30.dll");
    if (!d || *at != (void *)GetProcAddress(d, name)) return FALSE;
    poke((BYTE *)at, (BYTE *)&to, sizeof to);
    return TRUE;
}

static BOOL detour(BYTE *, DWORD, const BYTE *, int, void *, void **, BYTE *);
static void speedUpEntities(BYTE *m, BYTE *stub)
{
    static const BYTE start[6] = { 0x81,0xec,0x9c,0x01,0,0 };
    static const BYTE mov16[5] = { 0xb9,0x10,0,0,0 }, rep[2] = { 0xf3,0xa5 }, pipe[5] = { 0xa1,0xb1,0x0b,0x27,0x10 };
    unsigned k;
    if (m != (BYTE *)0x10000000) { note("PowerRender moved, no entity speed-up"); return; }
    for (k = 0; k < ARRAYSIZE(copies); k++) {
        BYTE *at = m + copies[k].rva, b[16];
        int n = copies[k].n;
        if (memcmp(at, mov16, 5) || memcmp(at + 5, copies[k].set, n) || memcmp(at + 5 + n, rep, 2)) { note("a copy looks different"); continue; }
        memcpy(b, copies[k].set, n);
        b[n] = 0xe8;
        *(LONG *)(b + n + 1) = (BYTE *)copy64 - (at + n + 5);
        b[n + 5] = b[n + 6] = 0x90;
        poke(at, b, n + 7);
    }
    if (!patchImport(m, 0x18b2e4, "D3DXMatrixMultiply", fastMatMul)) note("matrix multiply not found");
    if (!patchImport(m, 0x18b2f0, "D3DXVec4Transform", fastVec4)) note("vector transform not found");
    if (!patchImport(m, 0x18b2e0, "D3DXMatrixTranslation", fastMove)) note("matrix move not found");
    if (!patchImport(m, 0x18b2f8, "D3DXMatrixScaling", fastScale)) note("matrix scaling not found");
    if (!patchCall(m + 0x1ef1c, m + 0x16060, fastSphere) || !patchCall(m + 0x1f13c, m + 0x426e0, fastContains)) note("sphere calls not found");
    for (k = 0; k < 3; k++) {       /* a stored triangle is three copies of 60 bytes */
        static const DWORD at[3] = { 0x1ae40, 0x1ae63, 0x1ae88 };
        static const BYTE was[7] = { 0xb9,0x0f,0,0,0,0xf3,0xa5 }, nop2[2] = { 0x90,0x90 };
        if (memcmp(m + at[k], was, 7)) { note("a triangle copy looks different"); continue; }
        poke(m + at[k] + 5, nop2, 2);
        pokeCall(m + at[k], copy60);
    }
    if (!patchCall(m + 0x5f1f5, m + 0x180e0, fastStored)) note("see-through triangles not found");
    {   /* CBench: the developers' own timers, two per unit per frame, each copying
         * its name into new memory. Leave the object empty and stopped. */
        static const BYTE was[12] = { 0x6a,0xff,0x68,0xe3,0x80,0x18,0x10,0x64,0xa1,0,0,0 };
        BYTE jmp[5] = { 0xe9 };
        *(LONG *)(jmp + 1) = (BYTE *)benchThunk - (m + 0xb8af0 + 5);
        if (memcmp(m + 0xb8af0, was, 12)) note("developer timers look different"); else poke(m + 0xb8af0, jmp, 5);
    }
    {   /* ExpandPolys makes room for only 100 more see-through triangles at a
         * time, clearing and copying megabytes each time; double it instead */
        static const BYTE was[10] = { 0x83,0xc6,0x64,0x8d,0x3c,0xb5,0,0,0,0 },     /* add esi,100 / lea edi,[esi*4] */
            now[10] = { 0x8d,0x74,0x36,0x64,0x8b,0xfe,0xc1,0xe7,0x02,0x90 };       /* lea esi,[esi+esi+100] / mov, shl edi */
        if (memcmp(m + 0x196d9, was, 10)) note("triangle room looks different"); else poke(m + 0x196d9, now, 10);
    }
    if (!patchCall(m + 0x2111b, m + 0x208d0, fastLight)) note("light directions not found");
    if (!patchCall(m + 0xb9687, m + 0xba630, fastQueue)) note("queue walk not found");
    {   /* square root of st(0): the original adds only error reports */
        static const BYTE was[8] = { 0x83,0xec,0x0c,0xdd,0x14,0x24,0xe8,0xcd }, now[3] = { 0xd9,0xfa,0xc3 };
        if (memcmp(m + 0x153f20, was, 8)) note("square root looks different"); else poke(m + 0x153f20, now, 3);
    }
    realNameCmp = (void *)(m + 0x15408b);
    if (!patchCall(m + 0x228bd, m + 0x15408b, nameCmp)) note("name check not found");
    if (memcmp(m + 0x22720, start, 6) || !detour(m, 0x22720, start, 6, entityThunk, &oldEntity, stub)) note("entity transform not found");
    realPipe = (void *)(m + 0x2aa40);
    if (memcmp(m + 0x2157e, pipe, 5) || !patchCall(m + 0x21601, m + 0x2aa40, restorePipe)) { note("pipeline switch not found"); return; }
    pokeCall(m + 0x2157e, readPipe);
}


/* Sends a routine of the game to "to". Its first n bytes, which must be
 * exactly "was" and hold no relative jumps, move to a stub that carries on in
 * the original. */
static BOOL detour(BYTE *base, DWORD rva, const BYTE *was, int n, void *to, void **orig, BYTE *stub)
{
    BYTE *at = base + rva;
    DWORD old;
    if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) return FALSE;
    memcpy(stub, was, n);
    stub[n] = 0xe9;
    *(LONG *)(stub + n + 1) = (at + n) - (stub + n + 5);
    *orig = stub;
    *(LONG *)(at + 1) = (BYTE *)to - (at + 5);
    at[0] = 0xe9;
    VirtualProtect(at, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, n);
    return TRUE;
}

static BOOL sameBytes(DWORD rva, const BYTE *b, SIZE_T n)
{
    BYTE got[16];
    SIZE_T k = 0;
    return ReadProcessMemory(GetCurrentProcess(), g_exe + rva, got, n, &k) && k == n && !memcmp(got, b, n);
}

/* Called in battle, when the game's code is in memory in its plain form. */
static void hookTrees(void)
{
    static const BYTE d[] = { 0x83,0xec,0x18,0x8b,0xc1 }, m[] = { 0x8b,0x44,0x24,0x04,0x83,0xec,0x0c },
        q[] = { 0x83,0xec,0x10,0x8b,0x01 }, v[] = { 0xe8,0xd0,0x00,0x09,0x00 },
        e[] = { 0xa1,0xa4,0x22,0x59,0x00 }, w[] = { 0x55,0x8b,0xec,0x83,0xec,0x20,0x83,0xe4,0xf0,0xd9,0xc0 },
        /* float to whole number: sub esp,8 / fisttp qword [esp] / pop eax / pop edx / ret */
        t[] = { 0x55,0x8b,0xec,0x83,0xe4,0xc0,0x83,0xec,0x74 }, r[] = { 0x83,0xec,0x20,0x8b,0x01,0x8b,0x51,0x04 },
        whole[] = { 0x83,0xec,8,0xdd,0x0c,0x24,0x58,0x5a,0xc3 };
    static int tried;
    BYTE *stub;
    if (tried || g_level > 0) return;
    tried = 1;
    g_exe = (BYTE *)GetModuleHandleA(NULL);
    if (!sameBytes(0xf0510, d, sizeof d) || !sameBytes(0xf0400, m, sizeof m) || !sameBytes(0xf09f0, q, sizeof q) ||
        !sameBytes(0x5c56b, v, sizeof v)) { note("the game's tree code looks different, no speed-up"); return; }
    stub = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    oldInView = g_exe + 0xec640;
    oldUnit = g_exe + 0xdce0;
    g_world.wrapTrees = (const int *)(g_exe + 0x1736cc);
    g_world.engine = (char *const *)(g_exe + 0x1921a8);
    g_world.camera = (char *const *)(g_pr + 0x259fa9);
    if (!detour(g_exe, 0xf0510, d, sizeof d, divThunk, &oldDiv, stub) || !detour(g_exe, 0xf0400, m, sizeof m, mulThunk, &oldMul, stub + 32) ||
        !detour(g_exe, 0xf09f0, q, sizeof q, sqrtThunk, &oldSqrt, stub + 64) ||
        !patchCall(g_exe + 0x5c56b, g_exe + 0xec640, inViewThunk)) { note("could not switch in the tree speed-up"); return; }
    g_treesReady = 1;
    g_exeBase = (char *)g_exe;
    oldTree = g_exe + 0x53b30;
    oldFar = g_exe + 0x5b4d0;
    if (!sameBytes(0x53b30, t, sizeof t) || !patchCall(g_exe + 0x5c7cf, g_exe + 0x53b30, treeThunk)) note("tree drawing not found");
    if (!sameBytes(0x5b4d0, r, sizeof r) || !patchCall(g_exe + 0x5c58e, g_exe + 0x5b4d0, farThunk)) note("tree distance not found");
    if (!patchCall(g_exe + 0xfcb14, g_exe + 0x10a2b0, fastClear)) note("grid clearing not found");
    if (!patchCall(g_exe + 0x53da7, g_exe + 0xdce0, unitThunk)) note("tree turning call not found");
    __builtin_cpu_init();
    g_avx2 = __builtin_cpu_supports("avx2");
    if (sameBytes(0x5c7ea, e, sizeof e)) { pokeCall(g_exe + 0x5c7ea, loopEnd); speedUpEntities(g_pr, stub + 128); }
    else note("end of the tree loop looks different");
    if (__builtin_cpu_supports("sse3") && sameBytes(0x10ac46, w, sizeof w)) poke(g_exe + 0x10ac46, whole, sizeof whole);
    else note("float conversion left as it is");
    note(g_avx2 ? "tree speed-up ready" : "tree speed-up ready, without AVX2");
}

/* PREngine::QuickSort: puts the numbers 0..n-1 in PowerRender's order array so
 * that key[order[i]] falls. The original is a shell sort. */
static void (THISCALL *realSort)(void *, const float *, UINT);
static void THISCALL fastSort(void *self, const float *key, UINT n)
{
    static DWORD *tmp;
    static UINT room;
    static DWORD count[3][2048];
    DWORD *order = *(DWORD **)(g_pr + 0x306b7f), *from, *to, *keys;
    UINT i, p;
    if (!g_fast || n < 48) { realSort(self, key, n); return; }
    if (n > room) {
        free(tmp);
        room = n + n / 2;
        tmp = malloc(room * 8);
        if (!tmp) { room = 0; realSort(self, key, n); return; }
    }
    keys = tmp + n;
    memset(count, 0, sizeof count);
    for (i = 0; i < n; i++) {           /* bits that sort as whole numbers, largest first */
        DWORD b = ((const DWORD *)key)[i];
        b = b >> 31 ? b : b ^ 0x7fffffff;
        keys[i] = b;
        count[0][b & 2047]++;
        count[1][b >> 11 & 2047]++;
        count[2][b >> 22]++;
    }
    for (p = 0; p < 3; p++) {
        DWORD sum = 0;
        for (i = 0; i < 2048; i++) { DWORD c = count[p][i]; count[p][i] = sum; sum += c; }
    }
    for (i = 0; i < n; i++) tmp[count[0][keys[i] & 2047]++] = i;
    from = tmp; to = order;
    for (i = 0; i < n; i++) to[count[1][keys[from[i]] >> 11 & 2047]++] = from[i];
    memcpy(tmp, order, n * 4);
    for (i = 0; i < n; i++) order[count[2][keys[tmp[i]] >> 22]++] = tmp[i];
}

static void hookPowerRender(void)
{
    BYTE *m = (BYTE *)GetModuleHandleA("PowerRender6_8.dll");
    IMAGE_NT_HEADERS *nt;
    if (g_pr) return;
    if (!m) { note("PowerRender6_8.dll not loaded; doing nothing"); return; }
    nt = (IMAGE_NT_HEADERS *)(m + ((IMAGE_DOS_HEADER *)m)->e_lfanew);
    if (nt->FileHeader.TimeDateStamp != PR_STAMP) { note("different PowerRender version, doing nothing"); return; }
    if (!patchCom(m)) { note("Direct3D calls look different, doing nothing"); return; }
    if (g_level >= 2) { note("the game crashed with more switched on last time, doing nothing"); return; }
    realQueue = (void *)(m + RVA_QUEUE);
    realNew = (void *)(m + RVA_NEW);
    realEnd = (void *)(m + RVA_END);
    realSprite = m + RVA_SPR;
    g_pr = m;
    if (!patchCall(m + RVA_CALL_QUEUE, m + RVA_QUEUE, hookQueue)) { g_pr = NULL; note("queue call not found"); return; }
    if (!patchCall(m + RVA_CALL_SPR, m + RVA_SPR, spriteThunk)) note("sprite call not found, no sprite count");
    if (!patchCall(m + RVA_CALL_END, m + RVA_END, hookEnd) || !patchCall(m + RVA_CALL_NEW, m + RVA_NEW, hookNew))
        note("frame calls not found, no DrawWorld time");
    realSort = (void *)(m + 0x6f370);
    if (g_level == 0 && (!patchCall(m + 0x1c089, m + 0x6f370, fastSort) || !patchCall(m + 0x5f03b, m + 0x6f370, fastSort) ||
                         !patchCall(m + 0x5f0dd, m + 0x6f370, fastSort))) note("sort calls not found");
    if (g_level == 1) note("the game crashed with the speed-up last time, timing only");
    note("hooked PowerRender6_8.dll");
}

/* ---- log -------------------------------------------- */

static void resetTotals(i64 t)
{
    t_world = t_queue = t_lock = t_draw = t_present = 0;
    n_batches = n_frames = 0;
    g_sprCount = 0;
    g_lastLog = t;
}

/* share of one processor core used since the last call: one thread, or the whole game */
static double cpuPercent(HANDLE thread, i64 *last, i64 span)
{
    FILETIME a, b, k, u;
    i64 t, d;
    if (!(thread ? GetThreadTimes(thread, &a, &b, &k, &u) : GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u))) return -1;
    t = ((i64)k.dwHighDateTime << 32) + k.dwLowDateTime + ((i64)u.dwHighDateTime << 32) + u.dwLowDateTime;
    d = t - *last;
    *last = t;
    return d / 1e7 / (span / (double)g_freq) * 100;
}


static void endFrame(void)
{
    static i64 cpuMain, cpuAll;
    i64 t = now(), span = t - g_lastLog;
    n_frames++;
    if (span < g_freq) return;
    {
        double ms = 1000.0 / g_freq / n_frames, frame = span * ms;
        double world = t_world * ms, pres = t_present * ms;
        g_sawSprites = n_batches > 0;
        if (g_log) {
            fprintf(g_log, "%.0f,%s,%.1f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%ld,%ld,%.0f,%.0f\n",
                    (t - g_start) / (double)g_freq, g_mode ? "fix" : "original",
                    n_frames * (double)g_freq / span, frame, frame - world - pres, world,
                    t_queue * ms, t_lock * ms, t_draw * ms, pres,
                    g_sprCount / n_frames, n_batches / n_frames, cpuPercent(GetCurrentThread(), &cpuMain, span),
                    cpuPercent(NULL, &cpuAll, span));
            fflush(g_log);
        }
    }
    /* change over only on a log line, so no line mixes the two */
    if (!g_compare) g_lastSwap = t;
    else if (!g_sawSprites || !(g_treesReady || (g_ring && !g_ringFail))) { g_mode = 0; g_lastSwap = t; }
    else if (t - g_lastSwap >= SWAP_SECONDS * g_freq) { g_mode = !g_mode; g_lastSwap = t; }
    if (g_compare && g_mode != g_fast) { g_fast = g_mode; if (g_fast) FIRST("tree speed-up on"); }
    resetTotals(now());
}

/* ---- device ------------------------------------------------------------ */

static HRESULT WINAPI prPresent(IDirect3DDevice9 *dev, const RECT *a, const RECT *b, HWND w, const RGNDATA *r)
{
    HRESULT hr;
    i64 t;
    int was = g_phase;
    g_dev = dev;
    g_phase = 3;
    t = now();
    hr = IDirect3DDevice9_Present(dev, a, b, w, r);
    t_present += now() - t;
    g_phase = was;
    ringCreate();
    endFrame();
    if (g_battleAt > 0 && now() - g_battleAt > 12 * g_freq) { saveStep('K'); g_battleAt = -1; }
    return hr;
}

static HRESULT WINAPI prReset(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS *pp)
{
    HRESULT hr;
    ringFree();                     /* must be gone before a reset, or it fails */
    hr = IDirect3DDevice9_Reset(dev, pp);
    note(SUCCEEDED(hr) ? "display reset" : "display reset refused, game will retry");
    resetTotals(now());
    return hr;
}

static ULONG WINAPI prRelease(IDirect3DDevice9 *dev)
{
    ringFree();                     /* our buffer would keep the display open */
    g_dev = NULL;
    g_gameVB = NULL;
    return IDirect3DDevice9_Release(dev);
}

static BOOL setMethod(void **tab, int i, void *to)
{
    DWORD old;
    if (!VirtualProtect(&tab[i], sizeof(void *), PAGE_READWRITE, &old)) return FALSE;
    tab[i] = to;
    VirtualProtect(&tab[i], sizeof(void *), old, &old);
    return TRUE;
}

static HRESULT WINAPI d3dCreateDevice(IDirect3D9 *d3d, UINT ad, D3DDEVTYPE ty, HWND w, DWORD fl,
                                      D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **out)
{
    HRESULT hr;
    if (!g_dev) note("opening the display");
    hr = ((HRESULT (WINAPI *)(IDirect3D9 *, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS *,
                              IDirect3DDevice9 **))g_d3dOrig[16])(d3d, ad, ty, w, fl, pp, out);
    if (FAILED(hr) && g_log) {
        fprintf(g_log, "# display refused: error %lx, %ux%u, windowed %d\n", hr,
                pp->BackBufferWidth, pp->BackBufferHeight, pp->Windowed);
        fflush(g_log);
    }
    if (SUCCEEDED(hr) && ty == D3DDEVTYPE_HAL && !g_dev) {
        D3DADAPTER_IDENTIFIER9 id;
        if (g_log && SUCCEEDED(IDirect3D9_GetAdapterIdentifier(d3d, ad, 0, &id))) {
            fprintf(g_log, "# card: %s, %ux%u, vsync setting %x, flags %lx\n", id.Description,
                    pp->BackBufferWidth, pp->BackBufferHeight, pp->PresentationInterval, fl);
            fflush(g_log);
        }
        g_dev = *out;
        g_gameVB = NULL;
        g_ringFail = g_mode = 0;
        g_lastSwap = now();
        resetTotals(now());
        hookPowerRender();
    }
    return hr;
}

/* ---- exports ------------------------------------------------------------ */

static FARPROC real(const char *name)
{
    if (!g_real) {
        char p[MAX_PATH];
        UINT n = GetSystemDirectoryA(p, MAX_PATH - 12);
        if (!n) return NULL;
        strcpy(p + n, "\\d3d9.dll");
        g_real = LoadLibraryA(p);
        if (!g_real) return NULL;
    }
    return GetProcAddress(g_real, name);
}

/* The log sits next to this DLL, whatever folder the game process runs from. */

static void openLog(void)
{
    static int tried;
    char p[MAX_PATH], *s;
    if (tried) return;
    tried = 1;
    if (!GetModuleFileNameA(g_self, p, MAX_PATH - 20)) return;
    s = strrchr(p, '\\');
    strcpy(s ? s + 1 : p, "SOW_timing.csv");
    g_log = fopen(p, "w");
    if (!g_log) return;
    fputs("seconds,mode,fps,frame_ms,outside_drawing_ms,drawworld_ms,sprites_ms,"
          "sprite_buffer_wait_ms,sprite_draw_ms,present_ms,sprites,sprite_batches,main_thread_cpu_pct,game_cpu_pct\n", g_log);
    fprintf(g_log, "# tree speed-up, public release 1\n");
    fflush(g_log);
}

/* SOW_step.txt remembers how the last battle went: R = was running, K = went
 * well, then the level used. After a crash the next start does one thing less. */
static void stepPath(char *p)
{
    char *s;
    *p = 0;
    GetModuleFileNameA(g_self, p, MAX_PATH - 20);
    s = strrchr(p, '\\');
    strcpy(s ? s + 1 : p, "SOW_step.txt");
}

static void saveStep(char c)
{
    char p[MAX_PATH];
    FILE *f;
    stepPath(p);
    f = fopen(p, "w");
    if (f) { fprintf(f, "%c%d\n", c, g_level); fclose(f); }
}

static void loadStep(void)
{
    char p[MAX_PATH], c;
    int n;
    FILE *f;
    stepPath(p);
    f = fopen(p, "r");
    if (!f) return;
    if (fscanf(f, "%c%d", &c, &n) == 2 && n >= 0 && n <= 2) g_level = c == 'R' && n < 2 ? n + 1 : n;
    fclose(f);
}

/* Writes down where a crash happened, then lets Windows and the game carry on. */
static LONG WINAPI onCrash(EXCEPTION_POINTERS *e)
{
    static int left = 12;
    DWORD c = e->ExceptionRecord->ExceptionCode, *sp = (DWORD *)e->ContextRecord->Esp;
    BYTE *at = e->ExceptionRecord->ExceptionAddress, *pr;
    HMODULE m = NULL;
    char name[MAX_PATH] = "no module", *s;
    int i, n = 0;
    if ((c != EXCEPTION_ACCESS_VIOLATION && c != EXCEPTION_ILLEGAL_INSTRUCTION && c != EXCEPTION_PRIV_INSTRUCTION &&
         c != EXCEPTION_INT_DIVIDE_BY_ZERO && c != EXCEPTION_STACK_OVERFLOW) || left <= 0 || !g_log)
        return EXCEPTION_CONTINUE_SEARCH;
    left--;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)at, &m) && m)
        GetModuleFileNameA(m, name, MAX_PATH);
    s = strrchr(name, '\\');
    fprintf(g_log, "# error %lx in %s at %lx", c, s ? s + 1 : name, (unsigned long)(at - (BYTE *)m));
    pr = (BYTE *)GetModuleHandleA("PowerRender6_8.dll");
    if (pr && c != EXCEPTION_STACK_OVERFLOW && !IsBadReadPtr(sp, 512 * 4)) {
        fputs(", PowerRender on stack:", g_log);
        for (i = 0; i < 512 && n < 8; i++)
            if (sp[i] > (DWORD)pr + 0x1000 && sp[i] < (DWORD)pr + 0x18b000) { n++; fprintf(g_log, " %lx", sp[i] - (DWORD)pr); }
    }
    fputc('\n', g_log);
    fflush(g_log);
    return EXCEPTION_CONTINUE_SEARCH;
}

static int beside(const char *name)     /* is there a file of this name next to the DLL? */
{
    char p[MAX_PATH], *s;
    GetModuleFileNameA(g_self, p, MAX_PATH - 20);
    s = strrchr(p, '\\');
    strcpy(s ? s + 1 : p, name);
    return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r)
{
    (void)r;
    if (why == DLL_PROCESS_DETACH && g_battleAt > 0) saveStep('K');   /* normal exit */
    if (why == DLL_PROCESS_ATTACH) {
        LARGE_INTEGER q;
        g_self = h;
        DisableThreadLibraryCalls(h);
        QueryPerformanceFrequency(&q);
        g_freq = q.QuadPart;
        g_start = now();
        AddVectoredExceptionHandler(1, onCrash);
        loadStep();
        {
            g_compare = beside("SOW_compare.txt");
        }
    }
    return TRUE;
}

IDirect3D9 *WINAPI my_Direct3DCreate9(UINT v)
{
    IDirect3D9 *(WINAPI *f)(UINT);
    IDirect3D9 *d;
    openLog();
    note("game asked for graphics");
    f = (void *)real("Direct3DCreate9");
    d = f ? f(v) : NULL;
    if (!d) { note(f ? "Windows graphics refused" : "Windows d3d9.dll could not be loaded"); return NULL; }
    note("Direct3DCreate9 ok");
    if (*(void ***)d != g_d3dTab) {
        g_d3dTab = *(void ***)d;
        memcpy(g_d3dOrig, g_d3dTab, sizeof g_d3dOrig);
        if (!setMethod(g_d3dTab, 16, d3dCreateDevice)) note("could not hook CreateDevice");
    }
    return d;
}

HRESULT WINAPI my_Direct3DCreate9Ex(UINT v, IDirect3D9Ex **o)
{
    HRESULT (WINAPI *f)(UINT, IDirect3D9Ex **) = (void *)real("Direct3DCreate9Ex");
    return f ? f(v, o) : D3DERR_NOTAVAILABLE;
}
int WINAPI my_BeginEvent(D3DCOLOR c, LPCWSTR s)
{ int (WINAPI *f)(D3DCOLOR, LPCWSTR) = (void *)real("D3DPERF_BeginEvent"); return f ? f(c, s) : -1; }
int WINAPI my_EndEvent(void)
{ int (WINAPI *f)(void) = (void *)real("D3DPERF_EndEvent"); return f ? f() : -1; }
void WINAPI my_SetMarker(D3DCOLOR c, LPCWSTR s)
{ void (WINAPI *f)(D3DCOLOR, LPCWSTR) = (void *)real("D3DPERF_SetMarker"); if (f) f(c, s); }
DWORD WINAPI my_GetStatus(void)
{ DWORD (WINAPI *f)(void) = (void *)real("D3DPERF_GetStatus"); return f ? f() : 0; }
void WINAPI my_SetOptions(DWORD o)
{ void (WINAPI *f)(DWORD) = (void *)real("D3DPERF_SetOptions"); if (f) f(o); }
BOOL WINAPI my_QueryRepeatFrame(void)
{ BOOL (WINAPI *f)(void) = (void *)real("D3DPERF_QueryRepeatFrame"); return f ? f() : FALSE; }
void WINAPI my_SetRegion(D3DCOLOR c, LPCWSTR s)
{ void (WINAPI *f)(D3DCOLOR, LPCWSTR) = (void *)real("D3DPERF_SetRegion"); if (f) f(c, s); }
void *WINAPI my_Validator(void)
{ void *(WINAPI *f)(void) = (void *)real("Direct3DShaderValidatorCreate9"); return f ? f() : NULL; }
void WINAPI my_DebugSetMute(void) {}
int WINAPI my_DebugSetLevel(void) { return 0; }
