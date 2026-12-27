// Machine state and x86 semantics for recompiled code (tools/recomp.py). Guest memory is a 4 GB window at JC2_BASE.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <type_traits>

#define AI inline __attribute__((always_inline))
#ifdef __aarch64__                                          // guest memory lies wherever the system puts it; one register always holds its address
register uint8_t* jc2_mem __asm__("x28");
extern "C" uint8_t* jc2_mem_at;
#define JC2_BASE ((uint64_t)jc2_mem)
AI void jc2_enter() { jc2_mem = jc2_mem_at; }               // first thing on every thread that touches guest memory
#else
#define JC2_BASE 0x100000000ull
AI void jc2_enter() {}
#endif

typedef float f4 __attribute__((vector_size(16))); typedef double d2 __attribute__((vector_size(16)));
typedef uint32_t u4 __attribute__((vector_size(16))); typedef int32_t i4 __attribute__((vector_size(16))); typedef uint64_t q2 __attribute__((vector_size(16)));
typedef uint16_t w8 __attribute__((vector_size(16))); typedef int16_t h8 __attribute__((vector_size(16))); typedef uint8_t b16 __attribute__((vector_size(16))); typedef int8_t c16 __attribute__((vector_size(16)));
union V { f4 f; d2 d; u4 u; i4 i; q2 q; w8 w; h8 h; b16 b; };

struct Cpu {
    union { uint32_t eax; uint16_t ax; struct { uint8_t al, ah; }; };
    union { uint32_t ecx; uint16_t cx; struct { uint8_t cl, ch; }; };
    union { uint32_t edx; uint16_t dx; struct { uint8_t dl, dh; }; };
    union { uint32_t ebx; uint16_t bx; struct { uint8_t bl, bh; }; };
    union { uint32_t esp; uint16_t sp; };
    union { uint32_t ebp; uint16_t bp; };
    union { uint32_t esi; uint16_t si; };
    union { uint32_t edi; uint16_t di; };
    uint8_t cf, zf, sf, of, pf, df, c0, c1, c2, c3;
    uint16_t fcw;
    uint32_t top, mxcsr, fs_base;
    alignas(16) V xmm[8];
    double st[8];
    int64_t sti[8];             // exact integer behind st[] after fild qword (used as a 64-bit copy)
    uint64_t mm[8];
    void* host;
};
// The state while a recompiled function runs: its registers are local variables, which the compiler keeps in machine
// registers. tools/recomp.py copies them from and to the Cpu around calls, only those that the other side can read.
struct Loc { uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi, top; uint8_t cf, zf, sf, of, pf, lt, c0, c1, c2, c3; f4 x[8]; uint64_t mm[8]; Cpu* c; };   // lt: sf != of
// Sets of registers: bits 0-7 eax ecx edx ebx esp ebp esi edi, 8-15 xmm, 16-23 mm, 24 x87 top, 25-30 cf zf sf of pf and the x87 condition codes.
#define EACH(X) X(0, eax, eax) X(1, ecx, ecx) X(2, edx, edx) X(3, ebx, ebx) X(4, esp, esp) X(5, ebp, ebp) X(6, esi, esi) X(7, edi, edi) \
    X(8, x[0], xmm[0].f) X(9, x[1], xmm[1].f) X(10, x[2], xmm[2].f) X(11, x[3], xmm[3].f) X(12, x[4], xmm[4].f) X(13, x[5], xmm[5].f) X(14, x[6], xmm[6].f) X(15, x[7], xmm[7].f) \
    X(16, mm[0], mm[0]) X(17, mm[1], mm[1]) X(18, mm[2], mm[2]) X(19, mm[3], mm[3]) X(20, mm[4], mm[4]) X(21, mm[5], mm[5]) X(22, mm[6], mm[6]) X(23, mm[7], mm[7]) \
    X(24, top, top) X(25, cf, cf) X(26, zf, zf) X(27, sf, sf) X(28, of, of) X(29, pf, pf) X(30, c0, c0) X(30, c1, c1) X(30, c2, c2) X(30, c3, c3)
template <uint32_t M> AI void lv(Loc& s) {
#define X(b, l, g) if constexpr (M >> b & 1) s.l = s.c->g;
    EACH(X)
#undef X
    if constexpr (M >> 27 & 3) s.lt = s.sf != s.of;
}
template <uint32_t M> AI void sv(const Loc& s) {
#define X(b, l, g) if constexpr (M >> b & 1) s.c->g = s.l;
    EACH(X)
#undef X
}
typedef void (*Fn)(Cpu&);

extern "C" {
void jc2_dispatch(Cpu& s, uint32_t target);                 // indirect call or jump to a guest address
void jc2_trap(Cpu& s, uint32_t at, const char* what);       // untranslatable or unreachable code was reached
void jc2_register(const uint32_t* addr, const Fn* fn, uint32_t n);
uint64_t jc2_rdtsc();
void jc2_cpuid(Cpu& s);
void jc2_spin();                                            // between two looks at memory that another thread is to change
}

#define AGAIN __asm__ volatile("" ::: "memory")             // before a jump back: memory may have changed since it was last read
#define SEEN __atomic_thread_fence(__ATOMIC_ACQUIRE)        // after reading what another thread sets: what it wrote before that is visible
#define G(a) ((void*)(JC2_BASE + (uint64_t)(uint32_t)(a)))
template <class T> AI T ld(uint32_t a) { T v; memcpy(&v, G(a), sizeof v); return v; }
#ifdef __aarch64__
// x86 makes stores visible to other threads in order and the game relies on it. Integers get that order here; sound for everything
// else too, as a thread finds other data through an integer (a flag, a pointer or a count) stored after it.
template <class T> AI void sto(uint32_t a, T v) {
    if constexpr (std::is_integral_v<T> && sizeof(T) <= 4) { if (sizeof(T) == 1 || !(a & (sizeof(T) - 1))) __atomic_store_n((T*)G(a), v, __ATOMIC_RELEASE); else { __atomic_thread_fence(__ATOMIC_RELEASE); memcpy(G(a), &v, sizeof v); } }
    else memcpy(G(a), &v, sizeof v);
}
#else
template <class T> AI void sto(uint32_t a, T v) { memcpy(G(a), &v, sizeof v); }
#endif
template <class T> AI void stk(uint32_t a, T v) { memcpy(G(a), &v, sizeof v); }          // a store to the thread's own stack
template <class S> AI void push(S& s, uint32_t v) { s.esp -= 4; stk<uint32_t>(s.esp, v); }
template <class S> AI uint32_t pop(S& s) { uint32_t v = ld<uint32_t>(s.esp); s.esp += 4; return v; }
AI uint32_t lo8(uint32_t r, uint8_t v) { return (r & 0xffffff00u) | v; }                  // parts of a register replaced
AI uint32_t hi8(uint32_t r, uint8_t v) { return (r & 0xffff00ffu) | (uint32_t)v << 8; }
AI uint32_t lo16(uint32_t r, uint16_t v) { return (r & 0xffff0000u) | v; }

// ---- integer flags ----
template <class T> constexpr int BITS = sizeof(T) * 8;
template <class T> AI int msb(T v) { return (v >> (BITS<T> - 1)) & 1; }
template <class T> AI int64_t sx(T a) { return (int64_t)((uint64_t)a << (64 - BITS<T>)) >> (64 - BITS<T>); }
template <class T> AI T szp(Loc& s, T r) { s.zf = r == 0; s.sf = msb(r); s.pf = !__builtin_parity(r & 0xff); s.lt = s.sf != s.of; return r; }
template <class T> AI T fadd(Loc& s, T a, T b) { T r = a + b; s.cf = r < a; s.of = msb<T>((a ^ r) & (b ^ r)); return szp(s, r); }
template <class T> AI T fadc(Loc& s, T a, T b) { uint64_t w = (uint64_t)a + b + s.cf; T r = (T)w; s.cf = (w >> BITS<T>) & 1; s.of = msb<T>((a ^ r) & (b ^ r)); return szp(s, r); }
template <class T> AI T fsub(Loc& s, T a, T b) { T r = a - b; s.cf = a < b; s.of = msb<T>((a ^ b) & (a ^ r)); szp(s, r); s.lt = sx(a) < sx(b); return r; }
template <class T> AI T fsbb(Loc& s, T a, T b) { uint64_t c = (uint64_t)b + s.cf; T r = (T)(a - c); s.cf = a < c; s.of = msb<T>((a ^ b) & (a ^ r)); return szp(s, r); }
template <class T> AI T flog(Loc& s, T r) { s.cf = s.of = 0; szp(s, r); s.lt = s.sf; return r; }
template <class T> AI T finc(Loc& s, T a) { T r = a + 1; s.of = r == (T)((T)1 << (BITS<T> - 1)); return szp(s, r); }
template <class T> AI T fdec(Loc& s, T a) { T r = a - 1; s.of = a == (T)((T)1 << (BITS<T> - 1)); szp(s, r); s.lt = sx(a) < 1; return r; }
template <class T> AI T fshl(Loc& s, T a, uint32_t c) { c &= 31; if (!c) return a; uint64_t w = (uint64_t)a << c; T r = (T)w; s.cf = (w >> BITS<T>) & 1; s.of = s.cf ^ msb(r); return szp(s, r); }
template <class T> AI T fshr(Loc& s, T a, uint32_t c) { c &= 31; if (!c) return a; s.cf = ((uint64_t)a >> (c - 1)) & 1; s.of = msb(a); return szp(s, (T)((uint64_t)a >> c)); }
template <class T> AI T fsar(Loc& s, T a, uint32_t c) { c &= 31; if (!c) return a; s.cf = (sx(a) >> (c - 1)) & 1; s.of = 0; return szp(s, (T)(sx(a) >> c)); }
AI uint32_t fshld(Loc& s, uint32_t a, uint32_t b, uint32_t c) { c &= 31; if (!c) return a; uint32_t r = (a << c) | (b >> (32 - c)); s.cf = (a >> (32 - c)) & 1; s.of = msb(a ^ r); return szp(s, r); }
AI uint32_t fshrd(Loc& s, uint32_t a, uint32_t b, uint32_t c) { c &= 31; if (!c) return a; uint32_t r = (a >> c) | (b << (32 - c)); s.cf = (a >> (c - 1)) & 1; s.of = msb(a ^ r); return szp(s, r); }
template <class T> AI T frol(Loc& s, T a, uint32_t c) { c &= 31; if (!c) return a; c &= BITS<T> - 1; T r = c ? (T)((a << c) | (a >> (BITS<T> - c))) : a; s.cf = r & 1; s.of = s.cf ^ msb(r); s.lt = s.sf != s.of; return r; }
template <class T> AI T fror(Loc& s, T a, uint32_t c) { c &= 31; if (!c) return a; c &= BITS<T> - 1; T r = c ? (T)((a >> c) | (a << (BITS<T> - c))) : a; s.cf = msb(r); s.of = msb(r) ^ ((r >> (BITS<T> - 2)) & 1); s.lt = s.sf != s.of; return r; }
template <class T> AI T frcl(Loc& s, T a, uint32_t c) { c = (c & 31) % (BITS<T> + 1); if (!c) return a; while (c--) { int o = msb(a); a = (T)(a << 1) | s.cf; s.cf = o; } s.of = s.cf ^ msb(a); s.lt = s.sf != s.of; return a; }
template <class T> AI T frcr(Loc& s, T a, uint32_t c) { c = (c & 31) % (BITS<T> + 1); if (!c) return a; s.of = s.cf ^ msb(a); while (c--) { int o = a & 1; a = (T)((a >> 1) | ((T)s.cf << (BITS<T> - 1))); s.cf = o; } s.lt = s.sf != s.of; return a; }
template <class T> AI T fimul(Loc& s, T a, T b) { int64_t p = sx(a) * sx(b); s.cf = s.of = p != sx((T)p); s.lt = s.sf != s.of; return (T)p; }
#define OV(e) s.cf = s.of = (e); s.lt = s.sf != s.of
#define AX uint16_t(s.eax)
#define DXAX (uint32_t(uint16_t(s.edx)) << 16 | AX)
#define EDXEAX (uint64_t(s.edx) << 32 | s.eax)
AI void mul8(Loc& s, uint8_t b) { uint16_t p = uint8_t(s.eax) * b; s.eax = lo16(s.eax, p); OV(p > 255); }
AI void mul16(Loc& s, uint16_t b) { uint32_t p = (uint32_t)AX * b; s.eax = lo16(s.eax, p); s.edx = lo16(s.edx, p >> 16); OV(p > 65535); }
AI void mul32(Loc& s, uint32_t b) { uint64_t p = (uint64_t)s.eax * b; s.eax = p; s.edx = p >> 32; OV(s.edx != 0); }
AI void imul8(Loc& s, uint8_t b) { int p = (int8_t)s.eax * (int8_t)b; s.eax = lo16(s.eax, p); OV(p != (int8_t)p); }
AI void imul16(Loc& s, uint16_t b) { int p = (int16_t)s.eax * (int16_t)b; s.eax = lo16(s.eax, p); s.edx = lo16(s.edx, p >> 16); OV(p != (int16_t)p); }
AI void imul32(Loc& s, uint32_t b) { int64_t p = (int64_t)(int32_t)s.eax * (int32_t)b; s.eax = p; s.edx = p >> 32; OV(p != (int32_t)p); }
AI void div8(Loc& s, uint8_t b) { uint16_t n = AX; s.eax = lo16(s.eax, uint8_t(n / b) | uint8_t(n % b) << 8); }
AI void div16(Loc& s, uint16_t b) { uint32_t n = DXAX; s.eax = lo16(s.eax, n / b); s.edx = lo16(s.edx, n % b); }
AI void div32(Loc& s, uint32_t b) { if (!s.edx) { uint32_t n = s.eax; s.eax = n / b; s.edx = n % b; return; } uint64_t n = EDXEAX; s.eax = n / b; s.edx = n % b; }
AI void idiv8(Loc& s, uint8_t b) { int n = (int16_t)s.eax, d = (int8_t)b; s.eax = lo16(s.eax, uint8_t(n / d) | uint8_t(n % d) << 8); }
AI void idiv16(Loc& s, uint16_t b) { int n = (int)DXAX, d = (int16_t)b; s.eax = lo16(s.eax, n / d); s.edx = lo16(s.edx, n % d); }
AI void idiv32(Loc& s, uint32_t b) { int64_t n = (int64_t)EDXEAX, d = (int32_t)b; if (n == (int32_t)n && d != -1) { int x = n, y = d; s.eax = x / y; s.edx = x % y; return; } s.eax = n / d; s.edx = n % d; }
#undef OV
#undef AX
#undef DXAX
#undef EDXEAX
AI uint32_t getflags(Loc& s) { return s.cf | 2u | s.pf << 2 | s.zf << 6 | s.sf << 7 | 0x200u | s.c->df << 10 | s.of << 11; }
AI void setflags(Loc& s, uint32_t f) { s.cf = f & 1; s.pf = f >> 2 & 1; s.zf = f >> 6 & 1; s.sf = f >> 7 & 1; s.c->df = f >> 10 & 1; s.of = f >> 11 & 1; s.lt = s.sf != s.of; }
template <class T> AI T axadd(uint32_t a, T v) { return __atomic_fetch_add((T*)G(a), v, __ATOMIC_SEQ_CST); }
template <class T> AI T axchg(uint32_t a, T v) { return __atomic_exchange_n((T*)G(a), v, __ATOMIC_SEQ_CST); }
template <class T> AI T acas(uint32_t a, T e, T v) { __atomic_compare_exchange_n((T*)G(a), &e, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return e; }

// ---- string instructions ----
template <class T> AI void movs1(Loc& s) { sto<T>(s.edi, ld<T>(s.esi)); int d = s.c->df ? -(int)sizeof(T) : (int)sizeof(T); s.esi += d; s.edi += d; }
template <class T> AI void stos1(Loc& s) { sto<T>(s.edi, (T)s.eax); s.edi += s.c->df ? -(int)sizeof(T) : (int)sizeof(T); }
template <class T> AI void lods1(Loc& s) { T v = ld<T>(s.esi); s.eax = sizeof(T) == 1 ? lo8(s.eax, v) : sizeof(T) == 2 ? lo16(s.eax, v) : v; s.esi += s.c->df ? -(int)sizeof(T) : (int)sizeof(T); }
template <class T> AI void cmps1(Loc& s) { fsub<T>(s, ld<T>(s.esi), ld<T>(s.edi)); int d = s.c->df ? -(int)sizeof(T) : (int)sizeof(T); s.esi += d; s.edi += d; }
template <class T> AI void scas1(Loc& s) { fsub<T>(s, (T)s.eax, ld<T>(s.edi)); s.edi += s.c->df ? -(int)sizeof(T) : (int)sizeof(T); }

// ---- x87: values are doubles (the CRT runs the FPU at 53-bit precision) ----
AI double* st_(Cpu& s) { return s.st; }
AI double* st_(Loc& s) { return s.c->st; }
#define ST(i) (st_(s)[(s.top + (i)) & 7])
template <class S> AI void fpush(S& s, double v) { s.top = (s.top - 1) & 7; st_(s)[s.top] = v; }
template <class S> AI void fpop(S& s) { s.top = (s.top + 1) & 7; }
AI void fild64(Loc& s, int64_t v) { fpush(s, (double)v); s.c->sti[s.top] = v; }
AI double fround(Loc& s, double v) { switch (s.c->fcw >> 10 & 3) { case 0: return __builtin_nearbyint(v); case 1: return __builtin_floor(v); case 2: return __builtin_ceil(v); default: return __builtin_trunc(v); } }
template <class T> AI T fint(Loc& s, double v, bool chop = false) {      // out of range gives the integer indefinite
    v = chop ? __builtin_trunc(v) : fround(s, v);
    const double lim = (double)(1ull << (BITS<T> - 1));
    return v >= -lim && v < lim ? (T)(int64_t)v : (T)((T)1 << (BITS<T> - 1));
}
AI uint64_t fint64(Loc& s, bool chop = false) {
    double v = s.c->st[s.top]; int64_t e = s.c->sti[s.top];
    return (double)e == v && (e > (1ll << 53) || e < -(1ll << 53)) ? (uint64_t)e : fint<uint64_t>(s, v, chop);
}
AI void fcom(Loc& s, double a, double b) { bool u = a != a || b != b; s.c0 = u || a < b; s.c2 = u; s.c3 = u || a == b; }
AI void fcomi(Loc& s, double a, double b) { bool u = a != a || b != b; s.cf = u || a < b; s.pf = u; s.zf = u || a == b; s.of = s.sf = s.lt = 0; }
AI uint16_t fsw(Loc& s) { return s.c0 << 8 | s.c1 << 9 | s.c2 << 10 | (s.top & 7) << 11 | s.c3 << 14; }
AI void fxam(Loc& s) { double v = ST(0); s.c1 = __builtin_signbit(v); s.c0 = v != v || __builtin_isinf(v); s.c2 = v == v && v != 0; s.c3 = v == 0; }
double jc2_ld80(uint32_t a);
void jc2_st80(uint32_t a, double v);

// ---- SSE: a register is an f4, seen as other vector types where needed ----
#define SH __builtin_shufflevector
#ifdef __x86_64__
AI int32_t cvtt(double v) { return __builtin_ia32_cvttsd2si((d2){v, 0}); }                 // out of range gives 0x80000000
AI int32_t cvtt(float v) { return __builtin_ia32_cvttss2si((f4){v, 0, 0, 0}); }
AI f4 x_cvttps2dq(f4 b) { return (f4)__builtin_ia32_cvttps2dq(b); }
#else
AI int32_t cvtt(double v) { return v >= -2147483648.0 && v < 2147483648.0 ? (int32_t)v : (int32_t)0x80000000; }
AI f4 x_cvttps2dq(f4 b) { i4 r; for (int k = 0; k < 4; ++k) r[k] = cvtt(b[k]); return (f4)r; }
#endif
AI int32_t cvtr(Loc& s, double v) { switch (s.c->mxcsr >> 13 & 3) { case 0: v = __builtin_nearbyint(v); break; case 1: v = __builtin_floor(v); break; case 2: v = __builtin_ceil(v); break; default: v = __builtin_trunc(v); } return cvtt(v); }
AI f4 x_cvtps2dq(Loc& s, f4 b) { i4 r; for (int k = 0; k < 4; ++k) r[k] = cvtr(s, b[k]); return (f4)r; }
template <class T> struct Vec; template <> struct Vec<float> { typedef f4 t; }; template <> struct Vec<double> { typedef d2 t; }; template <> struct Vec<uint32_t> { typedef u4 t; };
template <> struct Vec<uint64_t> { typedef q2 t; }; template <> struct Vec<uint16_t> { typedef w8 t; }; template <> struct Vec<uint8_t> { typedef b16 t; };
template <class T> AI T lane(f4 a, int k) { return ((typename Vec<T>::t)a)[k]; }
template <class T> AI f4 put(f4 a, int k, T v) { auto r = (typename Vec<T>::t)a; r[k] = v; return (f4)r; }
template <class T> AI f4 only(T v) { typename Vec<T>::t r{}; r[0] = v; return (f4)r; }     // the rest is zero
#define OP4(n, e, one) AI f4 x_##n##ps(f4 a, f4 b) { return e; } AI f4 x_##n##pd(f4 a_, f4 b_) { d2 a = (d2)a_, b = (d2)b_; return (f4)(e); } \
    AI f4 x_##n##ss(f4 r, float b) { float a = r[0]; r[0] = one; return r; } AI f4 x_##n##sd(f4 r_, double b) { d2 r = (d2)r_; double a = r[0]; r[0] = one; return (f4)r; }
OP4(add, a + b, a + b) OP4(sub, a - b, a - b) OP4(mul, a * b, a * b) OP4(div, a / b, a / b) OP4(min, a < b ? a : b, a < b ? a : b) OP4(max, a > b ? a : b, a > b ? a : b)
AI f4 x_sqrtps(f4, f4 b) { f4 r; for (int k = 0; k < 4; ++k) r[k] = __builtin_sqrtf(b[k]); return r; }
AI f4 x_sqrtpd(f4, f4 b) { d2 r; for (int k = 0; k < 2; ++k) r[k] = __builtin_sqrt(((d2)b)[k]); return (f4)r; }
AI f4 x_sqrtss(f4 a, float b) { a[0] = __builtin_sqrtf(b); return a; }
AI f4 x_sqrtsd(f4 a, double b) { return put<double>(a, 0, __builtin_sqrt(b)); }
AI f4 x_rcpps(f4, f4 b) { return 1.0f / b; }
AI f4 x_rcpss(f4 a, float b) { a[0] = 1.0f / b; return a; }
AI f4 x_rsqrtps(f4 a, f4 b) { return 1.0f / x_sqrtps(a, b); }
AI f4 x_rsqrtss(f4 a, float b) { a[0] = 1.0f / __builtin_sqrtf(b); return a; }
template <int P, class R, class T> AI R cmpv(T a, T b) {
    R r = (P & 3) == 0 ? (R)(a == b) : (P & 3) == 1 ? (R)(a < b) : (P & 3) == 2 ? (R)(a <= b) : (R)(a != a) | (R)(b != b);
    return P & 4 ? ~r : r;
}
template <int P> AI f4 x_cmpps(f4 a, f4 b) { return (f4)cmpv<P, i4>(a, b); }
template <int P> AI f4 x_cmppd(f4 a, f4 b) { return (f4)cmpv<P, q2>((d2)a, (d2)b); }
template <int P, class T> AI bool cmp1(T a, T b) { bool r = (P & 3) == 0 ? a == b : (P & 3) == 1 ? a < b : (P & 3) == 2 ? a <= b : a != a || b != b; return P & 4 ? !r : r; }
template <int P> AI f4 x_cmpss(f4 a, float b) { return put<uint32_t>(a, 0, cmp1<P>(a[0], b) ? ~0u : 0); }
template <int P> AI f4 x_cmpsd(f4 a, double b) { return put<uint64_t>(a, 0, cmp1<P>(((d2)a)[0], b) ? ~0ull : 0); }
#define OPV(n, T, e) AI f4 x_##n(f4 a_, f4 b_) { T a = (T)a_, b = (T)b_; return (f4)(e); }
OPV(and, u4, a & b) OPV(andn, u4, ~a & b) OPV(or, u4, a | b) OPV(xor, u4, a ^ b)
OPV(paddb, b16, a + b) OPV(paddw, w8, a + b) OPV(paddd, u4, a + b) OPV(paddq, q2, a + b) OPV(psubb, b16, a - b) OPV(psubw, w8, a - b) OPV(psubd, u4, a - b) OPV(psubq, q2, a - b)
OPV(pmullw, w8, a * b) OPV(pcmpeqb, b16, a == b) OPV(pcmpeqw, w8, a == b) OPV(pcmpeqd, u4, a == b) OPV(pcmpgtb, c16, a > b) OPV(pcmpgtw, h8, a > b) OPV(pcmpgtd, i4, a > b)
AI f4 x_pmulhw(f4 a, f4 b) { w8 r; for (int k = 0; k < 8; ++k) r[k] = ((h8)a)[k] * ((h8)b)[k] >> 16; return (f4)r; }
AI f4 x_pmulhuw(f4 a, f4 b) { w8 r; for (int k = 0; k < 8; ++k) r[k] = (uint32_t)((w8)a)[k] * ((w8)b)[k] >> 16; return (f4)r; }
AI f4 x_pmaddwd(f4 a, f4 b) { i4 al = (i4)((u4)a << 16) >> 16, bl = (i4)((u4)b << 16) >> 16, ah = (i4)a >> 16, bh = (i4)b >> 16; return (f4)((u4)al * (u4)bl + (u4)ah * (u4)bh); }
#define SHIFT(n, T, bits, op) AI f4 x_##n(f4 a, uint64_t c) { return c < bits ? (f4)((T)a op (int)c) : f4{}; }
SHIFT(psllw, w8, 16, <<) SHIFT(pslld, u4, 32, <<) SHIFT(psllq, q2, 64, <<) SHIFT(psrlw, w8, 16, >>) SHIFT(psrld, u4, 32, >>) SHIFT(psrlq, q2, 64, >>)
AI f4 x_psraw(f4 a, uint64_t c) { return (f4)((h8)a >> (int)(c < 15 ? c : 15)); }
AI f4 x_psrad(f4 a, uint64_t c) { return (f4)((i4)a >> (int)(c < 31 ? c : 31)); }
template <int... I> struct Seq {};
template <int N, int... I> struct Mk : Mk<N - 1, N - 1, I...> {}; template <int... I> struct Mk<0, I...> { typedef Seq<I...> t; };
template <int N, int... I> AI f4 bytes_(f4 a, f4 b, Seq<I...>) { return (f4)SH((b16)a, (b16)b, (I + N)...); }
template <int N> AI f4 x_pslldq(f4 a) { return bytes_<16 - N>(f4{}, a, typename Mk<16>::t()); }
template <int N> AI f4 x_psrldq(f4 a) { return bytes_<N>(a, f4{}, typename Mk<16>::t()); }
template <int N> AI f4 x_shufps(f4 a, f4 b) { return SH(a, b, N & 3, N >> 2 & 3, 4 + (N >> 4 & 3), 4 + (N >> 6 & 3)); }
template <int N> AI f4 x_pshufd(f4, f4 b) { return SH(b, b, N & 3, N >> 2 & 3, N >> 4 & 3, N >> 6 & 3); }
template <int N> AI f4 x_shufpd(f4 a, f4 b) { return (f4)SH((d2)a, (d2)b, N & 1, 2 + (N >> 1 & 1)); }
template <int N> AI f4 x_pshuflw(f4, f4 b) { return (f4)SH((w8)b, (w8)b, N & 3, N >> 2 & 3, N >> 4 & 3, N >> 6 & 3, 4, 5, 6, 7); }
template <int N> AI f4 x_pshufhw(f4, f4 b) { return (f4)SH((w8)b, (w8)b, 0, 1, 2, 3, 4 + (N & 3), 4 + (N >> 2 & 3), 4 + (N >> 4 & 3), 4 + (N >> 6 & 3)); }
#define MIX(n, T, ...) AI f4 x_##n(f4 a, f4 b) { return (f4)SH((T)a, (T)b, __VA_ARGS__); }
MIX(unpcklps, f4, 0, 4, 1, 5) MIX(unpckhps, f4, 2, 6, 3, 7) MIX(unpcklpd, d2, 0, 2) MIX(unpckhpd, d2, 1, 3) MIX(punpckldq, f4, 0, 4, 1, 5) MIX(punpckhdq, f4, 2, 6, 3, 7) MIX(punpcklqdq, d2, 0, 2) MIX(punpckhqdq, d2, 1, 3)
MIX(punpcklwd, w8, 0, 8, 1, 9, 2, 10, 3, 11) MIX(punpckhwd, w8, 4, 12, 5, 13, 6, 14, 7, 15)
MIX(punpcklbw, b16, 0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23) MIX(punpckhbw, b16, 8, 24, 9, 25, 10, 26, 11, 27, 12, 28, 13, 29, 14, 30, 15, 31)
template <class T> AI T clampv(T a, int lo, int hi) { typedef std::remove_cvref_t<decltype(a[0])> E; T l = a - a + (E)lo, h = a - a + (E)hi; a = a < l ? l : a; return a > h ? h : a; }
AI f4 x_packssdw(f4 a, f4 b) { return (f4)SH((h8)clampv((i4)a, -32768, 32767), (h8)clampv((i4)b, -32768, 32767), 0, 2, 4, 6, 8, 10, 12, 14); }
AI f4 pack8(f4 a, f4 b, int lo, int hi) { return (f4)SH((b16)clampv((h8)a, lo, hi), (b16)clampv((h8)b, lo, hi), 0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30); }
AI f4 x_packsswb(f4 a, f4 b) { return pack8(a, b, -128, 127); }
AI f4 x_packuswb(f4 a, f4 b) { return pack8(a, b, 0, 255); }
AI uint32_t x_movmskps(f4 a) { u4 v = (u4)a >> 31; return v[0] | v[1] << 1 | v[2] << 2 | v[3] << 3; }
AI uint32_t x_movmskpd(f4 a) { q2 v = (q2)a >> 63; return uint32_t(v[0]) | uint32_t(v[1]) << 1; }
AI uint32_t x_pmovmskb(f4 a) { q2 v = (q2)((b16)a >> 7); const uint64_t m = 0x0102040810204080ull; return uint32_t(v[0] * m >> 56) | uint32_t(v[1] * m >> 56) << 8; }
AI f4 x_cvtdq2ps(f4 b) { return __builtin_convertvector((i4)b, f4); }
AI f4 x_cvtps2pd(f4 b) { return (f4)d2{b[0], b[1]}; }
AI f4 x_cvtpd2ps(f4 b) { return f4{float(((d2)b)[0]), float(((d2)b)[1]), 0, 0}; }

// ---- MMX: eight 64-bit registers (kept apart from x87) ----
typedef uint8_t b8v __attribute__((vector_size(8))); typedef int8_t c8v __attribute__((vector_size(8))); typedef uint16_t w4v __attribute__((vector_size(8)));
typedef int16_t h4v __attribute__((vector_size(8))); typedef uint32_t u2v __attribute__((vector_size(8))); typedef int32_t i2v __attribute__((vector_size(8)));
union M { uint64_t q; uint32_t u[2]; int32_t i[2]; uint16_t w[4]; int16_t h[4]; uint8_t b[8]; int8_t c[8]; float f[2]; };
template <class R> AI R satp(int v, int lo, int hi) { return (R)(v < lo ? lo : v > hi ? hi : v); }
#define MX(name, n, F, X) AI uint64_t mmx_##name(uint64_t x, uint64_t y) { const M a{x}, b{y}; M r; for (int k = 0; k < (n); ++k) r.F[k] = (X); return r.q; }
#define MV(name, T, e) AI uint64_t mmx_##name(uint64_t x, uint64_t y) { T a = (T)x, b = (T)y; return (uint64_t)(e); }
MV(paddb, b8v, a + b) MV(paddw, w4v, a + b) MV(paddd, u2v, a + b) MV(psubb, b8v, a - b) MV(psubw, w4v, a - b) MV(psubd, u2v, a - b)
MV(pcmpeqb, b8v, a == b) MV(pcmpeqw, w4v, a == b) MV(pcmpeqd, u2v, a == b) MV(pcmpgtb, c8v, a > b) MV(pcmpgtw, h4v, a > b) MV(pcmpgtd, i2v, a > b)
MX(paddsb, 8, c, satp<int8_t>(a.c[k] + b.c[k], -128, 127)) MX(paddsw, 4, h, satp<int16_t>(a.h[k] + b.h[k], -32768, 32767)) MX(paddusb, 8, b, satp<uint8_t>(a.b[k] + b.b[k], 0, 255)) MX(paddusw, 4, w, satp<uint16_t>(a.w[k] + b.w[k], 0, 65535))
MX(psubsb, 8, c, satp<int8_t>(a.c[k] - b.c[k], -128, 127)) MX(psubsw, 4, h, satp<int16_t>(a.h[k] - b.h[k], -32768, 32767)) MX(psubusb, 8, b, satp<uint8_t>(a.b[k] - b.b[k], 0, 255)) MX(psubusw, 4, w, satp<uint16_t>(a.w[k] - b.w[k], 0, 65535))
AI uint64_t mmx_pand(uint64_t a, uint64_t b) { return a & b; }
AI uint64_t mmx_pandn(uint64_t a, uint64_t b) { return ~a & b; }
AI uint64_t mmx_por(uint64_t a, uint64_t b) { return a | b; }
AI uint64_t mmx_pxor(uint64_t a, uint64_t b) { return a ^ b; }
MV(pmullw, w4v, a * b) MX(pmulhw, 4, w, uint16_t(a.h[k] * b.h[k] >> 16)) MX(pmaddwd, 2, u, uint32_t(a.h[2 * k] * b.h[2 * k]) + uint32_t(a.h[2 * k + 1] * b.h[2 * k + 1]))
#define MS(name, T, bits, op) AI uint64_t mmx_##name(uint64_t a, uint64_t c) { return c < bits ? (uint64_t)((T)a op (int)c) : 0; }
MS(psllw, w4v, 16, <<) MS(pslld, u2v, 32, <<) MS(psrlw, w4v, 16, >>) MS(psrld, u2v, 32, >>) MS(psllq, uint64_t, 64, <<) MS(psrlq, uint64_t, 64, >>)
AI uint64_t mmx_psraw(uint64_t a, uint64_t c) { return (uint64_t)((h4v)a >> (int)(c < 15 ? c : 15)); }
AI uint64_t mmx_psrad(uint64_t a, uint64_t c) { return (uint64_t)((i2v)a >> (int)(c < 31 ? c : 31)); }
AI uint64_t mmx_packssdw(uint64_t a, uint64_t b) { return (uint64_t)SH((h4v)clampv((i2v)a, -32768, 32767), (h4v)clampv((i2v)b, -32768, 32767), 0, 2, 4, 6); }
AI uint64_t mpack(uint64_t a, uint64_t b, int lo, int hi) { return (uint64_t)SH((b8v)clampv((h4v)a, lo, hi), (b8v)clampv((h4v)b, lo, hi), 0, 2, 4, 6, 8, 10, 12, 14); }
AI uint64_t mmx_packsswb(uint64_t a, uint64_t b) { return mpack(a, b, -128, 127); }
AI uint64_t mmx_packuswb(uint64_t a, uint64_t b) { return mpack(a, b, 0, 255); }
#define MP(name, T, ...) AI uint64_t mmx_##name(uint64_t a, uint64_t b) { return (uint64_t)SH((T)a, (T)b, __VA_ARGS__); }
MP(punpcklbw, b8v, 0, 8, 1, 9, 2, 10, 3, 11) MP(punpckhbw, b8v, 4, 12, 5, 13, 6, 14, 7, 15) MP(punpcklwd, w4v, 0, 4, 1, 5) MP(punpckhwd, w4v, 2, 6, 3, 7) MP(punpckldq, u2v, 0, 2) MP(punpckhdq, u2v, 1, 3)
