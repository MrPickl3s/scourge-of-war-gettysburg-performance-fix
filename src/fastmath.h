#define THISCALL __attribute__((thiscall))
typedef long long i64;
#ifdef DLL                           /* plain names for the DLL's assembler */
#define NAME(n) __asm__(n)
#else
#define NAME(n)
#endif
i64 *THISCALL fastDiv(i64 *self, const i64 *by) NAME("_fastDivC");
i64 *THISCALL fastMul(i64 *self, const i64 *by) NAME("_fastMulC");
i64 *THISCALL fastSqrt(const i64 *self, i64 *out) NAME("_fastSqrtC");   /* 0 = not handled */
extern int g_avx2 NAME("_g_avx2");
int fracAvx2(unsigned long long a, unsigned long long b, unsigned *left);
int THISCALL fastView(const void *self, const i64 *at) NAME("_fastView");  /* -1 = not handled */
float *__stdcall fastMatMul(float *out, const float *a, const float *b);
float *__stdcall fastVec4(float *out, const float *a, const float *b);
typedef struct TreeWorld { const int *wrapTrees; char *const *engine, *const *camera; } TreeWorld;
int THISCALL treeStep(const void *self, const i64 *at, void **frame, const TreeWorld *w) NAME("_treeStep");
int THISCALL fastUnit(i64 *v) NAME("_fastUnit");                        /* 0 = not handled */
typedef struct Matrix { float f[16]; } Matrix;
void THISCALL fastSphere(const float *self, Matrix m, float *out);
int THISCALL fastContains(const float *plane, const float *s);
float *__stdcall fastMove(float *m, float x, float y, float z);
float *__stdcall fastScale(float *m, float x, float y, float z);
extern unsigned g_treeAt, g_treeHits, g_treeSkips;
int THISCALL fastEntity(char *e) NAME("_fastEntity");                   /* 0 = not handled */
void THISCALL fastTriangle(char *self, const char *a, const char *b, const char *c);
void THISCALL fastStored(char *self, const char *a, const char *b, const char *c);
void THISCALL fastQueue(char *self);
float THISCALL fastTree(char *kind, int angle, i64 x, i64 z, int ground, int always, float size, int alpha,
                        float rise, float y, int flat) NAME("_fastTree");
i64 *THISCALL fastFar(const i64 *a, i64 *out, const i64 *b, const i64 *by) NAME("_fastFar");
void THISCALL fastLight(char *e, char *seg, char *tr);
extern char *g_exeBase;
extern unsigned g_treesFast, g_treesGame;
int loopPlain(const char *t);
void loopTree(char *t, double X, double Z, const i64 *from);
void *__cdecl fastClear(char *at, int c, unsigned int n);
