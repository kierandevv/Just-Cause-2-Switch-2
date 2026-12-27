// Compares translated instructions with what Unicorn computed (cases from tools/lifttest.py).
#include "cpu.h"
#include "os.h"
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include "ops.inc"
#ifdef __aarch64__
uint8_t* jc2_mem_at;
#endif
extern "C" void jc2_dispatch(Cpu&, uint32_t) {}
extern "C" void jc2_trap(Cpu&, uint32_t, const char*) {}
extern "C" uint64_t jc2_rdtsc() { return 0; }
extern "C" void jc2_cpuid(Cpu&) {}
extern "C" void jc2_spin() {}
#pragma pack(push, 1)
struct State { uint32_t g[8]; uint8_t fl[6], pad[2]; uint8_t xmm[128]; double st[8]; uint32_t x; };
struct Case { uint32_t op; State in; uint32_t blk[3]; uint8_t before[3][64]; State out; uint8_t after[3][64]; };
#pragma pack(pop)
static bool near(double a, double b, double tol) { return (a != a && b != b) || a == b || fabs(a - b) <= tol * fmax(fabs(a), fabs(b)); }
static bool words(const uint8_t* a, const uint8_t* b, int n, double tol) {      // equal bytes, or NaN against NaN
    for (int k = 0; k < n; k += 4) {
        float x, y; memcpy(&x, a + k, 4); memcpy(&y, b + k, 4);
        if (memcmp(a + k, b + k, 4) && !(x != x && y != y) && !(tol && near(x, y, tol))) return false;
    }
    return true;
}
int main(int argc, char** argv) {
#ifdef __aarch64__
    jc2_mem_at = (uint8_t*)os_map(1ull << 32); jc2_enter(); if (!jc2_mem) return perror("guest memory"), 2;
#else
    if (!os_map_at(JC2_BASE, 1ull << 32)) return perror("guest memory"), 2;
#endif
    FILE* f = fopen(argv[1], "rb"); Case c; size_t n = 0, bad = 0;
    std::map<std::string, std::pair<int, int>> by; std::map<std::string, std::string> ex;
    while (f && fread(&c, sizeof c, 1, f) == 1) {
        const Op& op = OPS[c.op]; Cpu s{}; std::string why, nm = op.name;
        uint32_t* g[8] = {&s.eax, &s.ecx, &s.edx, &s.ebx, &s.esp, &s.ebp, &s.esi, &s.edi};
        uint8_t* fl[6] = {&s.cf, &s.pf, &s.zf, &s.sf, &s.of, &s.df};
        for (int k = 0; k < 8; k++) *g[k] = c.in.g[k], s.st[k] = c.in.st[k];
        for (int k = 0; k < 6; k++) *fl[k] = c.in.fl[k];
        for (int k = 0; k < 8; k++) { uint64_t q; memcpy(&q, &s.st[k], 8); s.mm[k] = q << 1 ? 1ull << 63 | (q & ((1ull << 52) - 1)) << 11 : 0; }   // mm = the x87 mantissa
        memcpy(s.xmm, c.in.xmm, 128); s.fcw = c.in.x; s.mxcsr = 0x1f80;
        for (int k = 0; k < 3; k++) memcpy(G(c.blk[k]), c.before[k], 64);
        op.fn(s);
        bool approx = nm.find("rcp") == 0 || nm.find("rsqrt") == 0;
        for (int k = 0; k < 8; k++) if (*g[k] != c.out.g[k]) why += " reg" + std::to_string(k);
        for (int k = 0; k < 6; k++) if (*fl[k] != c.out.fl[k] && !strchr(op.undef, "cpzsod"[k])) why += std::string(" flag ") + "cpzsod"[k];
        if (!words((uint8_t*)s.xmm, c.out.xmm, 128, approx ? 1e-3 : 0)) why += " xmm";
        bool mmx = strstr(op.text, " mm") || strstr(op.text, ", mm");      // sharing registers with x87 is not modelled
        for (int k = 0; k < 8 && !mmx; k++) if (!near(s.st[k], c.out.st[k], 1e-14)) { char b[99]; snprintf(b, 99, " st[%d]=%.17g want %.17g", k, s.st[k], c.out.st[k]); why += b; }
        if (s.top != (c.out.x >> 11 & 7)) why += " top";
        for (int k = 0; k < 3; k++) if (!words((uint8_t*)G(c.blk[k]), c.after[k], 64, 0)) why += " mem" + std::to_string(k);
        n++; auto& e = by[nm]; e.first++;
        if (!why.empty()) { bad++; if (!e.second++) ex[nm] = std::string(op.text) + " ->" + why; }
    }
    printf("%zu cases, %zu mnemonics, %zu mismatches\n", n, by.size(), bad);
    for (auto& e : by) if (e.second.second) printf("  %-10s %d/%d  %s\n", e.first.c_str(), e.second.second, e.second.first, ex[e.first].c_str());
    return n == 0 || bad != 0;
}
