#include <chrono>
// MSVCR80: C runtime functions over guest memory.
#include "rt.h"
#include "dock.h"
#include "os.h"
#include "guest_jump.h"
#include <algorithm>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <map>
#include <mutex>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vector>

std::string rt_format(const char* f, uint32_t va, bool wide) {
    std::string r; char b[512];
    auto w32 = [&] { uint32_t v = ld<uint32_t>(va); va += 4; return v; };
    auto w64 = [&] { uint64_t v = ld<uint64_t>(va); va += 8; return v; };
    for (; *f; f++) {
        if (*f != '%') { r += *f; continue; }
        std::string sp = "%"; int prec = -1, width = 0; bool ll = false, l = false, h = false; f++;
        while (*f && strchr("-+ #0", *f)) sp += *f++;
        if (*f == '*') { width = (int)w32(); sp += std::to_string(width); f++; } else while (isdigit((uint8_t)*f)) width = width * 10 + *f - '0', sp += *f++;
        if (*f == '.') { f++; prec = 0; if (*f == '*') prec = (int)w32(), f++; else while (isdigit((uint8_t)*f)) prec = prec * 10 + *f++ - '0'; if (prec >= 0) sp += "." + std::to_string(prec); }
        for (;; f++) { if (!strncmp(f, "I64", 3)) ll = true, f += 2; else if (!strncmp(f, "I32", 3)) f += 2; else if (*f == 'l') { if (l) ll = true; l = true; } else if (*f == 'h') h = true; else if (*f != 'w' && *f != 'L') break; else l |= *f == 'w'; }
        if (!*f) break;
        switch (char c = *f) {
        case '%': r += '%'; break;
        case 'd': case 'i': if (ll) snprintf(b, 512, (sp + "lld").c_str(), (long long)w64()); else { int v = (int)w32(); snprintf(b, 512, (sp + "d").c_str(), h ? (short)v : v); } r += b; break;
        case 'u': case 'x': case 'X': case 'o': if (ll) snprintf(b, 512, (sp + "ll" + c).c_str(), (long long)w64()); else { uint32_t v = w32(); snprintf(b, 512, (sp + c).c_str(), h ? v & 0xffff : v); } r += b; break;
        case 'p': snprintf(b, 512, "%08X", w32()); r += b; break;
        case 'c': case 'C': snprintf(b, 512, (sp + "c").c_str(), (int)w32()); r += b; break;
        case 'e': case 'E': case 'f': case 'g': case 'G': { double v; uint64_t q = w64(); memcpy(&v, &q, 8); snprintf(b, 512, (sp + c).c_str(), v); r += b; break; }
        case 's': case 'S': { uint32_t p = w32(); bool wd = l || ((c == 'S') != wide && !h);
            std::string v = !p ? "(null)" : wd ? rt_wide(p) : prec >= 0 ? std::string(cs(p), strnlen(cs(p), prec)) : std::string(cs(p));
            if (prec >= 0) v.resize(std::min<size_t>(v.size(), prec));
            int pad = width - (int)v.size(); bool left = sp.find('-') != std::string::npos;
            if (pad > 0) v = left ? v + std::string(pad, ' ') : std::string(pad, ' ') + v;
            r += v; break; }
        case 'n': w32(); break;
        default: r += sp + c;
        }
    }
    return r;
}

static void err(int e) { sto<uint32_t>(self->errno_ptr, e); }
static double top(Cpu& s) { double v = ST(0); fpop(s); return v; }
static double x0(Cpu& s) { return s.xmm[0].d[0]; }
#define F(n) static void n(Cpu& s)
#define M1(n, e) F(ci_##n) { double x = ST(0); ST(0) = e; s.esp += 4; } F(sse_##n) { double x = x0(s); s.xmm[0].d[0] = e; s.esp += 4; }
#define M2(n, e) F(ci_##n) { double y = top(s), x = ST(0); ST(0) = e; s.esp += 4; } F(sse_##n) { double x = x0(s), y = s.xmm[1].d[0]; s.xmm[0].d[0] = e; s.esp += 4; }
M1(sin, sin(x)) M1(cos, cos(x)) M1(tan, tan(x)) M1(asin, asin(x)) M1(acos, acos(x)) M1(atan, atan(x)) M1(sqrt, sqrt(x)) M1(exp, exp(x)) M1(log, log(x)) M1(log10, log10(x))
M2(pow, pow(x, y)) M2(atan2, atan2(x, y)) M2(fmod, fmod(x, y))
#define RETF(v) do { fpush(s, v); s.esp += 4; return; } while (0)
F(c_floor) { RETF(floor(ARGD(0))); } F(c_ceil) { RETF(ceil(ARGD(0))); } F(c_atof) { RETF(atof(cs(ARG(0)))); }
F(c_frexp) { int e; double v = frexp(ARGD(0), &e); sto<int>(ARG(2), e); RETF(v); }
F(c_ldexp) { RETF(ldexp(ARGD(0), (int)ARG(2))); }
F(c_modf) { double i, v = modf(ARGD(0), &i); sto<double>(ARG(2), i); RETF(v); }
F(c_strtod) { char *b = cs(ARG(0)), *e; double v = strtod(b, &e); if (ARG(1)) sto<uint32_t>(ARG(1), ARG(0) + (e - b)); RETF(v); }
F(c_isnan) { CRET(isnan(ARGD(0))); } F(c_finite) { CRET(isfinite(ARGD(0))); }

F(c_malloc) { CRET(g_alloc(ARG(0))); } F(c_free) { g_free(ARG(0)); CRET(0); }
F(c_calloc) { uint32_t n = ARG(0) * ARG(1), p = g_alloc(n); if (p) memset(G(p), 0, n); CRET(p); }
F(c_realloc) { uint32_t p = ARG(0), n = ARG(1); if (!p) CRET(g_alloc(n)); if (!n) { g_free(p); CRET(0); } uint32_t q = g_alloc(n); if (q) { memcpy(G(q), G(p), std::min(n, g_size(p))); g_free(p); } CRET(q); }
F(c_amalloc) { CRET(g_alloc(ARG(0), ARG(1))); }
F(c_memcpy) { memmove(G(ARG(0)), G(ARG(1)), ARG(2)); CRET(ARG(0)); } F(c_memset) { memset(G(ARG(0)), ARG(1), ARG(2)); CRET(ARG(0)); }
F(c_memcpy_s) { if (ARG(3) > ARG(1)) CRET(34); memmove(G(ARG(0)), G(ARG(2)), ARG(3)); CRET(0); }
#define FIND(n, call) F(n) { char* b = cs(ARG(0)); const char* r = call; CRET(r ? ARG(0) + (uint32_t)(r - b) : 0); }
FIND(c_memchr, (const char*)memchr(b, ARG(1), ARG(2))) FIND(c_strchr, strchr(b, (int)ARG(1))) FIND(c_strrchr, strrchr(b, (int)ARG(1))) FIND(c_strstr, strstr(b, cs(ARG(1)))) FIND(c_strpbrk, strpbrk(b, cs(ARG(1))))
F(c_strcspn) { CRET(strcspn(cs(ARG(0)), cs(ARG(1)))); }
static int sg(int v) { return v < 0 ? -1 : v > 0; }
F(c_strncmp) { CRET(sg(strncmp(cs(ARG(0)), cs(ARG(1)), ARG(2)))); } F(c_strcoll) { CRET(sg(strcmp(cs(ARG(0)), cs(ARG(1))))); }
F(c_stricmp) { CRET(sg(strcasecmp(cs(ARG(0)), cs(ARG(1))))); } F(c_strnicmp) { CRET(sg(strncasecmp(cs(ARG(0)), cs(ARG(1)), ARG(2)))); }
F(c_strncpy) { strncpy(cs(ARG(0)), cs(ARG(1)), ARG(2)); CRET(ARG(0)); } F(c_strncat) { strncat(cs(ARG(0)), cs(ARG(1)), ARG(2)); CRET(ARG(0)); }
F(c_strcpy_s) { size_t n = strlen(cs(ARG(2))); if (n >= ARG(1)) { if (ARG(1)) *cs(ARG(0)) = 0; CRET(34); } memcpy(G(ARG(0)), G(ARG(2)), n + 1); CRET(0); }
F(c_wcsncpy) { uint32_t d = ARG(0), a = ARG(1); bool end = false; for (uint32_t k = 0; k < ARG(2); k++) { uint16_t c = end ? 0 : ld<uint16_t>(a + 2 * k); end |= !c; sto<uint16_t>(d + 2 * k, c); } CRET(d); }
F(c_strtok) { static thread_local char* save; char* r = strtok_r(ARG(0) ? cs(ARG(0)) : nullptr, cs(ARG(1)), &save); CRET(r ? (uint32_t)((uint64_t)r - JC2_BASE) : 0); }
F(c_atoi) { dock_args(ld<uint32_t>(s.esp)); CRET(atoi(cs(ARG(0)))); }
F(c_strtoul) { char *b = cs(ARG(0)), *e; uint32_t v = (uint32_t)strtoul(b, &e, ARG(2)); if (ARG(1)) sto<uint32_t>(ARG(1), ARG(0) + (e - b)); CRET(v); }
#define CT(n) F(c_##n) { CRET(n((uint8_t)ARG(0))); }
CT(isspace) CT(isdigit) CT(ispunct) CT(isalpha) CT(isalnum) CT(isprint) CT(isxdigit) CT(isupper) CT(islower) CT(iscntrl) CT(tolower) CT(toupper)
F(c_ismbblead) { CRET(0); }

static uint32_t put(uint32_t d, uint32_t n, const std::string& v) {      // _snprintf: no terminator when it does not fit
    if (v.size() < n) { memcpy(G(d), v.c_str(), v.size() + 1); return v.size(); }
    memcpy(G(d), v.data(), n); return v.size() == n ? n : ~0u;
}
F(c_sprintf) { CRET(put(ARG(0), ~0u, rt_format(cs(ARG(1)), s.esp + 12))); } F(c_vsprintf) { CRET(put(ARG(0), ~0u, rt_format(cs(ARG(1)), ARG(2)))); }
F(c_snprintf) { CRET(put(ARG(0), ARG(1), rt_format(cs(ARG(2)), s.esp + 16))); } F(c_vsnprintf) { CRET(put(ARG(0), ARG(1), rt_format(cs(ARG(2)), ARG(3)))); }
F(c_vsprintf_s) { std::string v = rt_format(cs(ARG(2)), ARG(3)); if (v.size() >= ARG(1)) { *cs(ARG(0)) = 0; CRET(-1); } CRET(put(ARG(0), ARG(1), v)); }
F(c_sprintf_s) { std::string v = rt_format(cs(ARG(2)), s.esp + 16); if (v.size() >= ARG(1)) { *cs(ARG(0)) = 0; CRET(-1); } CRET(put(ARG(0), ARG(1), v)); }
static int scan(const char* in, const char* f, uint32_t va) {
    const char* p = in; int n = 0;
    for (; *f; f++) {
        if (isspace((uint8_t)*f)) { while (isspace((uint8_t)*p)) p++; continue; }
        if (*f != '%') { if (*p != *f) return n; p++; continue; }
        f++; bool skip = *f == '*', l = false, h = false; if (skip) f++; int w = 0; while (isdigit((uint8_t)*f)) w = w * 10 + *f++ - '0';
        while (*f == 'l' || *f == 'h') l |= *f == 'l', h |= *f == 'h', f++;
        if (*f == '%') { if (*p++ != '%') return n; continue; }
        if (*f != 'c' && *f != '[' && *f != 'n') while (isspace((uint8_t)*p)) p++;
        uint32_t d = 0; if (!skip) d = ld<uint32_t>(va), va += 4;
        if (*f == 'n') { sto<int>(d, p - in); continue; }
        if (!*p) return n ? n : -1;
        std::string t(p, w ? strnlen(p, w) : strlen(p)); char* e;
        if (strchr("diuxX", *f)) { long long v = strtoll(t.c_str(), &e, *f == 'i' ? 0 : tolower(*f) == 'x' ? 16 : 10); if (e == t.c_str()) return n; p += e - t.c_str(); if (!skip) { if (h) sto<short>(d, v); else sto<int>(d, (int)v); } }
        else if (strchr("feg", *f)) { double v = strtod(t.c_str(), &e); if (e == t.c_str()) return n; p += e - t.c_str(); if (!skip) { if (l) sto<double>(d, v); else sto<float>(d, v); } }
        else {
            std::string set; bool neg = false; size_t k = 0;
            if (*f == '[') { f++; if (*f == '^') neg = true, f++; do { if (f[1] == '-' && f[2] != ']' && f[2]) { for (int c = (uint8_t)*f; c <= (uint8_t)f[2]; c++) set += c; f += 3; } else set += *f++; } while (*f && *f != ']');
                while (k < t.size() && (set.find(t[k]) != std::string::npos) != neg) k++; if (!k) return n; }
            else if (*f == 's') while (k < t.size() && !isspace((uint8_t)t[k])) k++; else k = w ? w : 1;
            if (!skip) { memcpy(G(d), p, k); if (*f != 'c') cs(d)[k] = 0; } p += k;
        }
        n += !skip;
    }
    return n;
}
F(c_sscanf) { CRET(scan(cs(ARG(0)), cs(ARG(1)), s.esp + 12)); }

// ---- files: a guest FILE is a small block whose address maps to the host FILE ----
static std::mutex fm; static std::map<uint32_t, FILE*> files; static uint32_t iob;
static FILE* hf(uint32_t p) { std::lock_guard l(fm); auto i = files.find(p); return i == files.end() ? nullptr : i->second; }
static uint32_t opened(const std::string& path, const std::string& mode) {
    bool wr = mode.find_first_of("wa+") != std::string::npos; std::string m; for (char c : mode) if (strchr("rwab+", c)) m += c;
    FILE* h = fopen(rt_path(path, wr).c_str(), m.c_str());
    rt_log("fopen %s (%s)%s", path.c_str(), mode.c_str(), h ? "" : " failed");
    if (!h) return err(ENOENT), 0;
    uint32_t p = g_alloc(32); memset(G(p), 0, 32); std::lock_guard l(fm); files[p] = h; return p;
}
uint32_t rt_iob() { if (!iob) { iob = g_alloc(96); memset(G(iob), 0, 96); std::lock_guard l(fm); files[iob] = stdin; files[iob + 32] = files[iob + 64] = stderr; } return iob; }
F(c_iob) { CRET(rt_iob()); }
F(c_fopen) { CRET(opened(cs(ARG(0)), cs(ARG(1)))); } F(c_wfopen) { CRET(opened(rt_wide(ARG(0)), rt_wide(ARG(1)))); }
F(c_fclose) { uint32_t p = ARG(0); FILE* h = hf(p); if (!h) CRET(-1); { std::lock_guard l(fm); files.erase(p); } g_free(p); CRET(fclose(h)); }
F(c_fread) { FILE* h = hf(ARG(3)); CRET(h ? fread(G(ARG(0)), ARG(1), ARG(2), h) : 0); } F(c_fwrite) { FILE* h = hf(ARG(3)); CRET(h ? fwrite(G(ARG(0)), ARG(1), ARG(2), h) : 0); }
F(c_fseek) { FILE* h = hf(ARG(0)); CRET(h ? fseek(h, (int)ARG(1), ARG(2)) : -1); } F(c_ftell) { FILE* h = hf(ARG(0)); CRET(h ? ftell(h) : -1); }
F(c_feof) { FILE* h = hf(ARG(0)); CRET(h ? feof(h) : 1); } F(c_ferror) { FILE* h = hf(ARG(0)); CRET(h ? ferror(h) : 1); } F(c_fflush) { FILE* h = hf(ARG(0)); CRET(h ? fflush(h) : 0); }
F(c_getc) { FILE* h = hf(ARG(0)); CRET(h ? getc(h) : -1); } F(c_ungetc) { FILE* h = hf(ARG(1)); CRET(h ? ungetc(ARG(0), h) : -1); } F(c_putc) { FILE* h = hf(ARG(1)); CRET(h ? putc(ARG(0), h) : -1); }
F(c_fgets) { FILE* h = hf(ARG(2)); CRET(h && fgets(cs(ARG(0)), ARG(1), h) ? ARG(0) : 0); } F(c_fputs) { FILE* h = hf(ARG(1)); CRET(h ? fputs(cs(ARG(0)), h) : -1); }
static uint32_t out(FILE* h, const std::string& v) { if (h) fwrite(v.data(), 1, v.size(), h); return v.size(); }
F(c_fprintf) { CRET(out(hf(ARG(0)), rt_format(cs(ARG(1)), s.esp + 12))); } F(c_vfprintf) { CRET(out(hf(ARG(0)), rt_format(cs(ARG(1)), ARG(2)))); }
F(c_printf) { CRET(out(stderr, rt_format(cs(ARG(0)), s.esp + 8))); } F(c_vprintf) { CRET(out(stderr, rt_format(cs(ARG(0)), ARG(1)))); }
F(c_fileno) { uint32_t p = ARG(0); CRET(iob && p >= iob && p < iob + 96 ? (p - iob) / 32 : 3); } F(c_isatty) { CRET(0); }
F(c_mkdir) { std::string p = rt_path(cs(ARG(0)), true); CRET(os_mkdir(p.c_str())); } F(c_wmkdir) { std::string p = rt_path(rt_wide(ARG(0)), true); CRET(os_mkdir(p.c_str())); }
F(c_remove) { std::string p = rt_path(cs(ARG(0)), true); CRET(remove(p.c_str())); }
F(c_stat) { struct stat t; if (stat(rt_path(cs(ARG(0)), false).c_str(), &t)) { err(ENOENT); CRET(-1); }
    uint32_t p = ARG(1); memset(G(p), 0, 48); sto<uint16_t>(p + 6, S_ISDIR(t.st_mode) ? 0x41ff : 0x81ff); sto<uint16_t>(p + 8, 1); sto<uint32_t>(p + 20, t.st_size); for (int k = 0; k < 3; k++) sto<int64_t>(p + 24 + 8 * k, t.st_mtime); CRET(0); }

// ---- time, random ----
F(c_time) { int64_t t = time(0); if (ARG(0)) sto<int64_t>(ARG(0), t); s.edx = (uint32_t)(t >> 32); CRET(t); }
// Milliseconds since the start. Not clock(): the console has none, and its CLOCKS_PER_SEC of 100 made a division by zero of the conversion
static const auto clock_start = std::chrono::steady_clock::now();
F(c_clock) { CRET(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - clock_start).count()); }
static uint32_t tmout(const tm& t) { static uint32_t b = g_alloc(36); int v[9] = {t.tm_sec, t.tm_min, t.tm_hour, t.tm_mday, t.tm_mon, t.tm_year, t.tm_wday, t.tm_yday, t.tm_isdst}; memcpy(G(b), v, 36); return b; }
static tm tmin_(uint32_t a) { int v[9]; memcpy(v, G(a), 36); tm t{}; t.tm_sec = v[0]; t.tm_min = v[1]; t.tm_hour = v[2]; t.tm_mday = v[3]; t.tm_mon = v[4]; t.tm_year = v[5]; t.tm_wday = v[6]; t.tm_yday = v[7]; t.tm_isdst = v[8]; return t; }
F(c_localtime) { time_t t = ld<int64_t>(ARG(0)); tm r; localtime_r(&t, &r); CRET(tmout(r)); } F(c_gmtime) { time_t t = ld<int64_t>(ARG(0)); tm r; gmtime_r(&t, &r); CRET(tmout(r)); }
F(c_mktime) { tm t = tmin_(ARG(0)); int64_t v = mktime(&t); s.edx = (uint32_t)(v >> 32); CRET(v); }
F(c_strftime) { tm t = tmin_(ARG(3)); CRET(strftime(cs(ARG(0)), ARG(1), cs(ARG(2)), &t)); }
F(c_ftime) { timespec n; clock_gettime(CLOCK_REALTIME, &n); uint32_t p = ARG(0); memset(G(p), 0, 16); sto<int64_t>(p, n.tv_sec); sto<uint16_t>(p + 8, n.tv_nsec / 1000000); CRET(0); }
F(c_ctime) { static uint32_t b = g_alloc(32); time_t t = ld<int64_t>(ARG(0)); ctime_r(&t, cs(b)); CRET(b); }
F(c_rename) { std::string a = rt_path(cs(ARG(0)), true), b = rt_path(cs(ARG(1)), true); CRET(rename(a.c_str(), b.c_str())); }
static thread_local uint32_t seed = 1;
F(c_rand) { seed = seed * 214013 + 2531011; CRET(seed >> 16 & 0x7fff); } F(c_srand) { seed = ARG(0); CRET(0); }

// ---- sorting: the comparator is guest code ----
F(c_qsort) {
    uint32_t b = ARG(0), n = ARG(1), w = ARG(2), f = ARG(3), t = g_alloc(2 * w + 32), u = t + ((w + 15) & ~15u);
    std::vector<uint32_t> ix(n), tmp(n); for (uint32_t k = 0; k < n; k++) ix[k] = k;
    std::string src(cs(b), (size_t)n * w); (void)t; (void)u;
    for (uint32_t step = 1; step < n; step *= 2) {            // merge sort: safe with inconsistent comparators
        for (uint32_t lo = 0; lo < n; lo += 2 * step) {
            uint32_t mid = std::min(lo + step, n), hi = std::min(lo + 2 * step, n), i = lo, j = mid, o = lo;
            while (o < hi) tmp[o++] = i < mid && (j >= hi || (int)rt_call(s, f, {b + ix[i] * w, b + ix[j] * w}, true) <= 0) ? ix[i++] : ix[j++];
        }
        ix.swap(tmp);
    }
    for (uint32_t k = 0; k < n; k++) memcpy(G(b + k * w), &src[(size_t)ix[k] * w], w);
    g_free(t); CRET(0);
}

// ---- startup and shutdown ----
F(c_zero) { CRET(0); } F(c_same) { CRET(ARG(0)); }
static uint32_t word(uint32_t v) { uint32_t p = g_alloc(4); sto<uint32_t>(p, v); return p; }
F(c_fmode) { static uint32_t p = word(0); CRET(p); } F(c_commode) { static uint32_t p = word(0); CRET(p); }
F(c_initterm) { for (uint32_t a = ARG(0), e = ARG(1); a < e; a += 4) if (uint32_t f = ld<uint32_t>(a)) rt_call(s, f, {}); CRET(0); }
F(c_initterm_e) { for (uint32_t a = ARG(0), e = ARG(1); a < e; a += 4) if (uint32_t f = ld<uint32_t>(a)) if (uint32_t r = rt_call(s, f, {})) CRET(r); CRET(0); }
F(c_getmainargs) { static uint32_t v = g_alloc(8), e = word(0); sto<uint32_t>(v, g_str("C:\\JC2\\JustCause2.exe")); sto<uint32_t>(v + 4, 0); sto<uint32_t>(ARG(0), 1); sto<uint32_t>(ARG(1), v); sto<uint32_t>(ARG(2), e); CRET(0); }
F(c_onexit) { CRET(ARG(0)); }
void rt_left(int code);
F(c_exit) { rt_log("exit(%d) called from %08x", (int)ARG(0), ld<uint32_t>(s.esp)); rt_left((int)ARG(0)); fflush(0); os_exit((int)ARG(0)); }
F(c_errno) { CRET(self->errno_ptr); } F(c_controlfp) { if (ARG(0)) sto<uint32_t>(ARG(0), 0x9001f); CRET(0); }
F(c_getenv) { CRET(0); } F(c_setlocale) { static uint32_t p = g_str("C"); CRET(p); }
F(c_strerror) { static uint32_t p = g_alloc(256); snprintf(cs(p), 256, "%s", strerror(ARG(0))); CRET(p); }
F(c_strtol) { char *b = cs(ARG(0)), *e; int32_t v = (int32_t)strtoll(b, &e, ARG(2)); if (ARG(1)) sto<uint32_t>(ARG(1), ARG(0) + (e - b)); CRET(v); }
F(c_wassert) { rt_die(s, ("assert: " + rt_wide(ARG(0)) + " in " + rt_wide(ARG(1)) + ":" + std::to_string(ARG(2))).c_str()); }
F(c_purecall) { rt_die(s, "pure virtual call"); } F(c_abort) { rt_die(s, "abort"); } F(c_invalid) { rt_die(s, "invalid parameter"); }
F(c_throw) {                                                 // name the thrown C++ type
    std::string n = "?"; if (uint32_t i = ARG(1)) { uint32_t a = ld<uint32_t>(i + 12); if (a && ld<uint32_t>(a)) n = cs(ld<uint32_t>(ld<uint32_t>(a + 4) + 4) + 8); }
    rt_die(s, ("C++ exception thrown (unwinding is not implemented): " + n).c_str());
}
static thread_local std::map<uint32_t, JmpBuf> jumps; static thread_local uint32_t jump_value;
JmpBuf* jc2_setjmp(Cpu& s, uint32_t g) { JmpBuf& j = jumps[g]; j.ebx = s.ebx; j.esi = s.esi; j.edi = s.edi; j.ebp = s.ebp; j.esp = s.esp; j.top = s.top; return &j; }
uint32_t jc2_jumped(Cpu& s) { return jump_value; }
F(c_longjmp) {
    auto i = jumps.find(ARG(0)); if (i == jumps.end()) rt_die(s, "longjmp without setjmp"); JmpBuf& j = i->second;
    jump_value = ARG(1) ? ARG(1) : 1; s.ebx = j.ebx; s.esi = j.esi; s.edi = j.edi; s.ebp = j.ebp; s.esp = j.esp; s.top = j.top; __builtin_longjmp(j.host, 1);
}
F(ex_ctor0) { sto<uint32_t>(s.ecx + 4, 0); sto<uint32_t>(s.ecx + 8, 0); RET(0, s.ecx); }
F(ex_ctorp) { sto<uint32_t>(s.ecx + 4, g_str(cs(ld<uint32_t>(ARG(0))))); sto<uint32_t>(s.ecx + 8, 1); RET(1, s.ecx); }
F(ex_copy) { uint32_t o = ARG(0), m = ld<uint32_t>(o + 4); sto<uint32_t>(s.ecx + 4, m ? g_str(cs(m)) : 0); sto<uint32_t>(s.ecx + 8, m != 0); RET(1, s.ecx); }
F(ex_dtor) { if (ld<uint32_t>(s.ecx + 8)) g_free(ld<uint32_t>(s.ecx + 4)); RET(0, 0); }
F(ex_what) { static uint32_t d = g_str("Unknown exception"); uint32_t m = ld<uint32_t>(s.ecx + 4); RET(0, m ? m : d); }
#define R "msvcr80!"
#define CI(n) {R "_CI" #n, ci_##n}
#define LM(n) {R "__libm_sse2_" #n, sse_##n}
static const Import T[] = {
    CI(sin), CI(cos), CI(tan), CI(asin), CI(acos), CI(atan), CI(sqrt), CI(exp), CI(log), CI(log10), CI(pow), CI(atan2), CI(fmod),
    LM(sin), LM(cos), LM(asin), LM(acos), LM(atan), LM(exp), LM(log), LM(log10), LM(pow), LM(atan2),
    {R "floor", c_floor}, {R "ceil", c_ceil}, {R "atof", c_atof}, {R "frexp", c_frexp}, {R "ldexp", c_ldexp}, {R "modf", c_modf}, {R "strtod", c_strtod}, {R "_isnan", c_isnan}, {R "_finite", c_finite},
    {R "malloc", c_malloc}, {R "free", c_free}, {R "calloc", c_calloc}, {R "realloc", c_realloc}, {R "_aligned_malloc", c_amalloc}, {R "_aligned_free", c_free},
    {R "memcpy", c_memcpy}, {R "memmove", c_memcpy}, {R "memset", c_memset}, {R "memcpy_s", c_memcpy_s}, {R "memmove_s", c_memcpy_s}, {R "memchr", c_memchr},
    {R "strchr", c_strchr}, {R "strrchr", c_strrchr}, {R "strstr", c_strstr}, {R "strpbrk", c_strpbrk}, {R "strcspn", c_strcspn}, {R "strncmp", c_strncmp}, {R "strcoll", c_strcoll}, {R "_stricmp", c_stricmp}, {R "_strnicmp", c_strnicmp},
    {R "strncpy", c_strncpy}, {R "strncat", c_strncat}, {R "strcpy_s", c_strcpy_s}, {R "wcsncpy", c_wcsncpy}, {R "strtok", c_strtok}, {R "atoi", c_atoi}, {R "atol", c_atoi}, {R "strtoul", c_strtoul}, {R "strtol", c_strtol}, {R "_wassert", c_wassert}, {R "_malloc_crt", c_malloc}, {R "_encoded_null", c_zero},
    {R "isspace", c_isspace}, {R "isdigit", c_isdigit}, {R "ispunct", c_ispunct}, {R "isalpha", c_isalpha}, {R "isalnum", c_isalnum}, {R "isprint", c_isprint}, {R "isxdigit", c_isxdigit}, {R "isupper", c_isupper}, {R "islower", c_islower}, {R "iscntrl", c_iscntrl}, {R "tolower", c_tolower}, {R "toupper", c_toupper}, {R "_ismbblead", c_ismbblead},
    {R "sprintf", c_sprintf}, {R "vsprintf", c_vsprintf}, {R "_snprintf", c_snprintf}, {R "_vsnprintf", c_vsnprintf}, {R "vsprintf_s", c_vsprintf_s}, {R "sprintf_s", c_sprintf_s}, {R "sscanf", c_sscanf},
    {R "__iob_func", c_iob}, {R "fopen", c_fopen}, {R "_wfopen", c_wfopen}, {R "fclose", c_fclose}, {R "fread", c_fread}, {R "fwrite", c_fwrite}, {R "fseek", c_fseek}, {R "ftell", c_ftell}, {R "feof", c_feof}, {R "ferror", c_ferror}, {R "fflush", c_fflush},
    {R "getc", c_getc}, {R "ungetc", c_ungetc}, {R "putc", c_putc}, {R "fgets", c_fgets}, {R "fputs", c_fputs}, {R "fprintf", c_fprintf}, {R "vfprintf", c_vfprintf}, {R "printf", c_printf}, {R "vprintf", c_vprintf}, {R "_fileno", c_fileno}, {R "_isatty", c_isatty},
    {R "_mkdir", c_mkdir}, {R "_wmkdir", c_wmkdir}, {R "remove", c_remove}, {R "_stat64i32", c_stat},
    {R "_time64", c_time}, {R "_ftime64", c_ftime}, {R "_ctime64", c_ctime}, {R "rename", c_rename}, {R "clock", c_clock}, {R "_localtime64", c_localtime}, {R "_gmtime64", c_gmtime}, {R "_mktime64", c_mktime}, {R "strftime", c_strftime}, {R "rand", c_rand}, {R "srand", c_srand}, {R "qsort", c_qsort},
    {R "__set_app_type", c_zero}, {R "__setusermatherr", c_zero}, {R "_configthreadlocale", c_zero}, {R "_lock", c_zero}, {R "_unlock", c_zero}, {R "_cexit", c_zero}, {R "_crt_debugger_hook", c_zero}, {R "_encode_pointer", c_same}, {R "_decode_pointer", c_same},
    {R "__p__fmode", c_fmode}, {R "__p__commode", c_commode}, {R "_initterm", c_initterm}, {R "_initterm_e", c_initterm_e}, {R "__getmainargs", c_getmainargs}, {R "_onexit", c_onexit}, {R "__dllonexit", c_onexit},
    {R "exit", c_exit}, {R "_exit", c_exit}, {R "_amsg_exit", c_exit}, {R "_errno", c_errno}, {R "_controlfp_s", c_controlfp}, {R "getenv", c_getenv}, {R "setlocale", c_setlocale}, {R "strerror", c_strerror},
    {R "longjmp", c_longjmp}, {R "_purecall", c_purecall}, {R "abort", c_abort}, {R "?terminate@@YAXXZ", c_abort}, {R "_invoke_watson", c_invalid}, {R "_invalid_parameter_noinfo", c_invalid}, {R "_CxxThrowException", c_throw},
    {R "??0exception@std@@QAE@XZ", ex_ctor0}, {R "??0exception@std@@QAE@ABQBD@Z", ex_ctorp}, {R "??0exception@std@@QAE@ABV01@@Z", ex_copy}, {R "??1exception@std@@UAE@XZ", ex_dtor}, {R "?what@exception@std@@UBEPBDXZ", ex_what},
};
IMPORTS(T)

// ---- the older C runtime (msvcrt.dll) of the sound and video libraries, where it differs ----
#define D1(n) F(d_##n) { RETF(n(ARGD(0))); }
D1(sin) D1(cos) D1(tan) D1(asin) D1(acos) D1(atan) D1(sqrt) D1(exp) D1(log) D1(log10) D1(fabs)
F(d_pow) { RETF(pow(ARGD(0), ARGD(2))); } F(d_atan2) { RETF(atan2(ARGD(0), ARGD(2))); } F(d_fmod) { RETF(fmod(ARGD(0), ARGD(2))); }
F(c_ftol) { Loc l; l.c = &s; int64_t v = (int64_t)fint<uint64_t>(l, top(s), true); s.edx = (uint32_t)(v >> 32); CRET(v); }
F(c_strlen) { CRET(strlen(cs(ARG(0)))); } F(c_strcpy) { char* a = cs(ARG(1)); memmove(G(ARG(0)), a, strlen(a) + 1); CRET(ARG(0)); } F(c_strcat) { strcat(cs(ARG(0)), cs(ARG(1))); CRET(ARG(0)); }
F(c_memcmp) { CRET(sg(memcmp(G(ARG(0)), G(ARG(1)), ARG(2)))); } F(c_abs) { CRET(abs((int)ARG(0))); }
F(c_wcstombs) { std::string v = rt_wide(ARG(1)); if (!ARG(0)) CRET(v.size()); size_t n = std::min<size_t>(v.size(), ARG(2)); memcpy(G(ARG(0)), v.data(), n); if (n < ARG(2)) cs(ARG(0))[n] = 0; CRET(n); }
F(c_wcstoul) { std::string v = rt_wide(ARG(0)); char* e; uint32_t r = (uint32_t)strtoul(v.c_str(), &e, ARG(2)); if (ARG(1)) sto<uint32_t>(ARG(1), ARG(0) + 2 * (e - v.c_str())); CRET(r); }
F(c_fullpath) { std::string v = cs(ARG(1)); if (v.size() < 2 || v[1] != ':') v = (v.empty() || v[0] != '\\' ? "C:\\JC2\\" : "C:") + v; uint32_t d = ARG(0) ? ARG(0) : g_alloc(260), n = ARG(0) ? ARG(2) : 260; if (v.size() >= n) CRET(0); memcpy(G(d), v.c_str(), v.size() + 1); CRET(d); }
F(c_stat32) { struct stat t; if (stat(rt_path(cs(ARG(0)), false).c_str(), &t)) { err(ENOENT); CRET(-1); }
    uint32_t p = ARG(1); memset(G(p), 0, 36); sto<uint16_t>(p + 6, S_ISDIR(t.st_mode) ? 0x41ff : 0x81ff); sto<uint16_t>(p + 8, 1); sto<uint32_t>(p + 20, t.st_size); for (int k = 0; k < 3; k++) sto<uint32_t>(p + 24 + 4 * k, t.st_mtime); CRET(0); }
#define DM(n) {R #n, d_##n}
static const Import T2[] = {
    DM(sin), DM(cos), DM(tan), DM(asin), DM(acos), DM(atan), DM(sqrt), DM(exp), DM(log), DM(log10), DM(fabs), DM(pow), DM(atan2), DM(fmod), {R "_ftol", c_ftol},
    {R "strlen", c_strlen}, {R "strcpy", c_strcpy}, {R "strcat", c_strcat}, {R "strcmp", c_strcoll}, {R "memcmp", c_memcmp}, {R "abs", c_abs}, {R "wcstombs", c_wcstombs}, {R "wcstoul", c_wcstoul}, {R "_fullpath", c_fullpath}, {R "_stat", c_stat32},
};
IMPORTS(T2)
