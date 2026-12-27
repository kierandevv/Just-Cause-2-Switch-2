// Loader, indirect-call dispatch, guest heap, paths and diagnostics.
#include "rt.h"
#include "os.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <dirent.h>
#include <map>
#include <mutex>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <thread>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

extern const uint32_t jc2_exe_crc;                  // written by tools/recomp.py
static const uint32_t IMAGE = 0x400000, HOST = 0xfe000000, HEAP_LO = 0x10000000, HEAP_HI = 0x7ff00000;
static int32_t* fn_at;                                        // recompiled function per guest address, relative to jc2_dispatch; 0: none
static Fn to_fn(int32_t d) { return (Fn)((char*)jc2_dispatch + d); }
#ifdef __aarch64__
uint8_t* jc2_mem_at;
#endif
std::atomic<int> rt_writing;
static void starts_good();
static const size_t HOST_STACK = 32 << 20;
void rt_thread(std::function<void()> f) { static const bool one = getenv("JC2_ONECORE"); os_thread([f] { if (one) os_pin(); jc2_enter(); f(); }, HOST_STACK); }
void rt_quit() { for (int k = 0; k < 500 && rt_writing; k++) std::this_thread::sleep_for(std::chrono::milliseconds(10)); rt_log("closed by the system"); starts_good(); os_exit(0); }
static std::map<std::string, Fn>& imports() { static std::map<std::string, Fn> m; return m; }
static struct { std::string first; Fn second; } host[4096]; static std::atomic<uint32_t> host_n;      // what each fake import address stands for. Never moves: other threads read it while it grows
std::string rt_game, rt_user;
thread_local Thread* self;
uint32_t heap_top = HEAP_LO;
static bool trace;

void jc2_register(const uint32_t* a, const Fn* f, uint32_t n) { if (!fn_at) fn_at = (int32_t*)os_zeroed(0x1000000 * 4); for (uint32_t k = 0; k < n; k++) fn_at[a[k]] = (int32_t)((char*)f[k] - (char*)jc2_dispatch); }
void rt_imports(const Import* t, int n) { for (int k = 0; k < n; k++) imports()[t[k].name] = t[k].fn; }

static std::atomic<bool> drawn;                              // a picture was shown
void rt_log(const char* f, ...) { char b[2048]; va_list v; va_start(v, f); vsnprintf(b, sizeof b, f, v); va_end(v); static const auto t0 = std::chrono::steady_clock::now(); fprintf(stderr, "%8.2f %s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), b);
#ifdef __SWITCH2__
    if (std::chrono::steady_clock::now() - t0 < std::chrono::minutes(2)) fflush(stderr), fsync(fileno(stderr));       // while it starts each line is on the card at once
#endif
}

// The class of a guest object, from the type information MSVC puts in front of its vtable
static const char* class_of(uint32_t p) {
    auto rd = [](uint32_t a) { return (a >= HEAP_LO && a < HEAP_HI - 16) || (a >= IMAGE && a < IMAGE + 0x10d2000 - 16) ? ld<uint32_t>(a) : 0u; };
    uint32_t v = rd(p), col = v >= IMAGE + 0x993000 && v < IMAGE + 0xc5f000 ? rd(v - 4) : 0, ti = col ? rd(col + 12) : 0;
    return ti && rd(ti + 8) == 0x56413f2e ? cs(ti + 8) : nullptr;                    // ".?AV"
}
static uint32_t guest_of(uint64_t at) {                         // the game's function that a place in the program belongs to, 0: none
    static const auto fns = [] { std::vector<std::pair<uint64_t, uint32_t>> v; for (uint32_t a = 0; a < 0x1000000; a++) if (fn_at[a]) v.push_back({(uint64_t)to_fn(fn_at[a]), a}); std::sort(v.begin(), v.end()); return v; }();
    auto f = std::upper_bound(fns.begin(), fns.end(), std::pair<uint64_t, uint32_t>{at, ~0u}); if (f == fns.begin()) return 0; --f;      // functions of one kind lie together; what is far past a start is host code
    return at - f->first < 0x20000 ? f->second : 0;
}
// The game functions the calling thread is in, innermost first
void rt_where() {
    void* at[120]; int n = os_backtrace(at, 120);
    std::string t = "in:"; int k = 0;
    for (int i = 0; i < n && k < 40; i++) if (uint32_t f = guest_of((uint64_t)at[i])) { char b[16]; snprintf(b, 16, " %x", f); t += b; k++; }
    rt_log("%s", t.c_str());
}
// If no picture has come for 20 seconds, the log gets what each of the game's threads is in: the return addresses on their stacks.
// Threads inside the game's own code have not saved their registers for a while, so theirs may be out of date.
// On Windows it also gets where each thread is in the program itself, which is right at any time: "f_..." are the game's functions, "+..." is host code.
struct Mark { std::atomic<const char*> at; std::atomic<uint32_t> n, times; }; static Mark marks[64]; static std::atomic<uint32_t> marks_n;
static std::string host_place(uint64_t a) { char b[32]; if (uint32_t f = guest_of(a)) snprintf(b, 32, " f_%x", f); else snprintf(b, 32, " +%llx", (unsigned long long)(a - (uint64_t)jc2_dispatch)); return b; }
static void tell_threads() {
    for (uint32_t k = 0, n = std::min<uint32_t>(marks_n, 64); k < n; k++) if (const char* w = marks[k].at) rt_log("  runtime: %s %u, %u times", w, marks[k].n.load(), marks[k].times.load());
    os_threads([](uint32_t id, uint64_t at, const uint64_t* st, size_t n) {
        std::string t = host_place(at); int k = 0; for (size_t i = 0; i < n && k < 12; i++) if (uint64_t v = st[i]; guest_of(v) && (*(uint8_t*)(v - 5) == 0xe8 || *(uint8_t*)(v - 2) == 0xff || *(uint8_t*)(v - 3) == 0xff)) t += host_place(v), k++;
        if (k || guest_of(at)) rt_log("  system's thread %u:%s", id, t.c_str());
    });
}
static std::vector<Thread*> threads; static std::mutex threads_m; static std::atomic<int64_t> alive_at;
static int64_t seconds() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static std::string stack_of(const Cpu& s, uint32_t top, int most) {
    std::string t; int n = 0; char b[16];
    for (uint32_t a = s.esp; n < most && a < s.esp + 0x2000 && a < top; a += 4) {
        uint32_t v = ld<uint32_t>(a); if (v <= 0x41000 || v >= 0xd92000) continue;                      // a return address follows a call instruction
        if (*(uint8_t*)G(v - 5) == 0xe8 || *(uint8_t*)G(v - 6) == 0xff || *(uint8_t*)G(v - 2) == 0xff || *(uint8_t*)G(v - 3) == 0xff) { snprintf(b, 16, " %x", v); t += b; n++; }
    }
    return t;
}
void rt_alive() { alive_at = seconds(); }
void rt_first_picture() { if (!drawn.exchange(true)) rt_log("first picture"); }
// JC2_WAITS=1, for tests: which of the game's wait loops really had to wait, how often and how long (jc2_spin)
struct Wait { std::atomic<uint64_t> at, looks, longest; std::atomic<uint32_t> times; }; static Wait waits[256]; static bool count_waits;
static uint64_t micros() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static void note_wait(uint64_t from) {
    static thread_local uint64_t last_from, last, began; static thread_local Wait* w; uint64_t t = micros();
    if (from != last_from || t - last > 200) { last_from = from; began = t; for (uint32_t k = 0; k < 256; k++) { uint64_t e = 0; if (waits[k].at.compare_exchange_strong(e, from) || e == from) { w = &waits[k]; break; } } if (w) w->times++; }
    last = t; if (!w) return; w->looks++; uint64_t d = t - began, m = w->longest; while (d > m && !w->longest.compare_exchange_weak(m, d)) {}
}
static void tell_waits() { for (Wait& w : waits) if (uint64_t a = w.at) rt_log("  waits:%s +%llx: %u times, %llu looks, %.3f ms at most", host_place(a).c_str(), (unsigned long long)(a - (uint64_t)to_fn(fn_at[guest_of(a)])), w.times.load(), (unsigned long long)w.looks, w.longest / 1000.); }
static void watch() {
    rt_alive(); rt_thread([] {
        for (int told = 0, round = 0; told < 3;) {
            std::this_thread::sleep_for(std::chrono::seconds(5)); if (count_waits && ++round % 12 == 0) rt_log("waits so far"), tell_waits();
            int64_t n = seconds() - alive_at; if (n < 20 || (n > 40 && told)) continue;
            told++; rt_log("no picture for %d seconds; the threads are in:", (int)n); std::lock_guard l(threads_m);
            for (Thread* t : threads) if (uint32_t top = ld<uint32_t>(t->cpu.fs_base + 4)) rt_log("  thread %u: eax=%x ecx=%x esi=%x edi=%x,%s", t->tid, t->cpu.eax, t->cpu.ecx, t->cpu.esi, t->cpu.edi, stack_of(t->cpu, top, 14).c_str());
            tell_threads(); tell_waits();
        }
    });
}
// The recorder (JC2_RECORD): every few milliseconds what all threads are in goes to a file of 128 blocks, the oldest of which is replaced. The
// Switch 2 can end a program that faults without telling it, so that the log just stops; tools/trace.py shows the last blocks.
static std::atomic<bool> recording{true};
void rt_mark(const char* what, uint32_t n) {
    static thread_local Mark* mine; if (!mine) mine = &marks[std::min(marks_n++, 63u)];
    mine->n.store(n, std::memory_order_relaxed); mine->at.store(what, std::memory_order_relaxed); mine->times.fetch_add(1, std::memory_order_relaxed);
}
static void record(const std::string& file) {
    os_thread([file] {
        os_thread_setup(1); jc2_enter(); int fd = open(file.c_str(), O_CREAT | O_TRUNC | O_RDWR | O_BINARY, 0644); if (fd < 0) return rt_log("no recorder file");
        static const size_t N = 8192; std::string t(N, ' '); for (int k = 0; k < 128; k++) if (write(fd, t.data(), N) != (ssize_t)N) return rt_log("the recorder cannot write");
#ifdef __SWITCH2__
        fsync(fd);
#endif
        auto from = std::chrono::steady_clock::now(); auto name = [](uint32_t k) { return k ? host[k - 1].first.c_str() : "-"; };
        for (uint32_t seq = 0; recording; seq++) {
            double at = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(); char b[400]; snprintf(b, sizeof b, "#%u %.4f\n", seq, at); t = b;
            for (uint32_t k = 0, n = std::min<uint32_t>(marks_n, 64); k < n; k++) if (const char* w = marks[k].at) { snprintf(b, sizeof b, "%u: %s %u, %u times\n", k, w, marks[k].n.load(), marks[k].times.load()); t += b; }
            if (threads_m.try_lock()) {
                for (Thread* h : threads) if (uint32_t top = ld<uint32_t>(h->cpu.fs_base + 4)) { snprintf(b, sizeof b, "%u in %s after %s eip", h->tid, name(h->in), name(h->was)); t += b; t += stack_of(h->cpu, top, 7) + "\n"; }
                threads_m.unlock();
            }
            t.resize(N - 1, ' '); t += '\n'; if (lseek(fd, (seq % 128) * N, SEEK_SET) < 0 || write(fd, t.data(), N) != (ssize_t)N) return rt_log("the recorder cannot write");
            std::this_thread::sleep_for(std::chrono::milliseconds(at < 180 ? 2 : 200));
        }
    }, 1 << 20);
}
// Starts that ended before two minutes of play are counted. Each further start leaves out one suspect, so that a few of them tell what is at fault.
static std::string starts_file; static int starts_all, starts_bad, starts_less; static std::string starts_proven = "-";      // starts_less: what is left out, see main; starts_proven: the build that last ran well
static const char* const BUILD = __TIME__; static const int STARTS = atoi(BUILD) * 10000 + atoi(BUILD + 3) * 100 + atoi(BUILD + 6);      // STARTS: another build begins afresh, with nothing left out
static void starts_save() { if (FILE* f = starts_file.empty() ? nullptr : fopen(starts_file.c_str(), "w")) { fprintf(f, "%d %d %d %d %s\n", starts_all, starts_bad, STARTS, starts_less, starts_proven.c_str()); fflush(f);
#ifdef __SWITCH2__
    fsync(fileno(f));
#endif
    fclose(f); } }
static void starts_good() { static std::atomic<bool> once; if (!once.exchange(true)) { starts_bad = 0; starts_proven = BUILD; starts_save(); const char* e = getenv("JC2_RECORD"); if (!e || atoi(e) < 2) recording = false; } }
void rt_left(int code) { if (!code) starts_good(); }           // the player left through the menu
void rt_die(Cpu& s, const char* why) {
    static std::mutex m; m.lock();
    rt_log("STOP: %s (thread %u)", why, self ? self->tid : 0);
    rt_log("eax=%08x ecx=%08x edx=%08x ebx=%08x esp=%08x ebp=%08x esi=%08x edi=%08x", s.eax, s.ecx, s.edx, s.ebx, s.esp, s.ebp, s.esi, s.edi);
    { const char* n[] = {"eax", "ecx", "edx", "ebx", "ebp", "esi", "edi"}; uint32_t v[] = {s.eax, s.ecx, s.edx, s.ebx, s.ebp, s.esi, s.edi}; for (int k = 0; k < 7; k++) if (const char* c = class_of(v[k])) rt_log("%s is a %s", n[k], c); }
    std::string t = "return addresses on the stack:" + (self ? stack_of(s, ld<uint32_t>(s.fs_base + 4), 24) : std::string());
    rt_log("%s", t.c_str());
    t = "frames:"; for (uint32_t b = s.ebp, n = 0; self && n < 16 && b >= s.esp && b < ld<uint32_t>(s.fs_base + 4) - 8 && !(b & 3); n++) { char c[16]; snprintf(c, 16, " %x", ld<uint32_t>(b + 4)); t += c; uint32_t u = ld<uint32_t>(b); if (u <= b) break; b = u; }
    rt_log("%s", t.c_str()); rt_where();
    if (getenv("JC2_DUMP")) if (FILE* f = fopen((rt_user + "/memory.bin").c_str(), "wb")) {              // for tools/peek.py: guest memory up to the end of the heap
        fseek(f, 0x10000, SEEK_SET); fwrite(G(0x10000), 1, heap_top - 0x10000, f); fclose(f);
    }
    fflush(0); os_exit(3);
}

void jc2_trap(Cpu& s, uint32_t at, const char* what) { char b[256]; snprintf(b, 256, "trap at %08x: %s", at, what); rt_die(s, b); }

static __attribute__((noinline)) void to_host(Cpu& s, uint32_t t);
void jc2_dispatch(Cpu& s, uint32_t t) {
    if (t < 0x1000000) [[likely]] if (int32_t d = fn_at[t]) [[likely]] return to_fn(d)(s);
    to_host(s, t);
}
static void to_host(Cpu& s, uint32_t t) {
    if (t >= HOST && (t - HOST) / 16 < host_n) {
        uint32_t k = (t - HOST) / 16; auto& h = host[k];
        if (trace) { static const char* only = getenv("JC2_TRACE_FROM"); static std::atomic<int> left{-1};       // a file name: the 200000 calls after its last opening
            if (!only) rt_log("  %s (from %x)", h.first.c_str(), ld<uint32_t>(s.esp));
            else { if (h.first == "kernel32!CreateFileA" && strstr(cs(ld<uint32_t>(s.esp + 4)), only)) left = 200000; if (left > 0 && left-- > 0) rt_log("  %u %s (from %x)", s.host ? ((Thread*)s.host)->tid : 0, h.first.c_str(), ld<uint32_t>(s.esp)); } }
        if (h.second) { Thread* me = (Thread*)s.host; if (!me) return h.second(s); uint32_t before = me->in.load(std::memory_order_relaxed); me->in.store(k + 1, std::memory_order_relaxed); h.second(s); me->was.store(k + 1, std::memory_order_relaxed); me->in.store(before, std::memory_order_relaxed); return; }
        rt_die(s, ("import not implemented: " + h.first).c_str());
    }
    char b[96]; snprintf(b, 96, "call to unknown address %08x from %08x", t, ld<uint32_t>(s.esp));
    rt_die(s, b);
}

// A fake address for a host function (GetProcAddress, import table)
static std::string alias(const std::string& n) { return n.compare(0, 7, "msvcrt!") ? n : "msvcr80!" + n.substr(7); }      // the DLLs use the older C runtime
uint32_t rt_proc(const std::string& given) {
    static std::mutex m; std::lock_guard l(m); std::string name = alias(given);
    for (size_t k = 0; k < host_n; k++) if (host[k].first == name) return HOST + 16 * k;
    auto i = imports().find(name);
    uint32_t k = host_n; if (k == 4096) rt_log("STOP: too many imports"), os_exit(5);
    host[k].first = name; host[k].second = i == imports().end() ? nullptr : i->second; host_n = k + 1;
    return HOST + 16 * k;
}
bool rt_has(const std::string& name) { return imports().count(alias(name)); }
// Imported variables: the import is the address of the value, not of a function. 0 if the name is not one of them.
uint32_t rt_iob();
uint32_t rt_data(const std::string& given) {
    static const std::map<std::string, uint32_t> data = {{"msvcp80!?npos@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@2IB", ~0u}, {"msvcp80!?_Raise_handler@std@@3P6AXABVexception@stdext@@@ZA", 0}, {"msvcr80!_adjust_fdiv", 0}, {"msvcr80!_acmdln", 1}};
    std::string n = alias(given); if (n == "msvcr80!_iob") return rt_iob();
    auto v = data.find(n); if (v == data.end()) return 0;
    uint32_t p = g_alloc(16); sto<uint32_t>(p, v->second == 1 ? g_str("C:\\JC2\\JustCause2.exe") : v->second); return p;
}
bool rt_starting = true;                                      // the DLLs are still being started

void jc2_spin() {                                             // the other thread may need this core
    os_shake(); if (count_waits) [[unlikely]] note_wait((uint64_t)__builtin_return_address(0));
    static thread_local uint32_t n; static thread_local std::chrono::steady_clock::time_point last; if (++n % 64) return os_pause();
    auto now = std::chrono::steady_clock::now(); if (now - last > std::chrono::milliseconds(1)) n = 0;                  // a new wait
    last = now; if (n < 4096) os_yield(); else std::this_thread::sleep_for(std::chrono::microseconds(50));
}
uint64_t jc2_rdtsc() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() * 3; }
void jc2_cpuid(Cpu& s) {                                      // an SSE2 CPU and nothing newer, which is all lift.py knows
    switch (s.eax) {
    case 0: s.eax = 1; s.ebx = 0x756e6547; s.edx = 0x49656e69; s.ecx = 0x6c65746e; break;
    case 1: s.eax = 0x6f6; s.ebx = 0x00040800; s.ecx = 0; s.edx = 0x07808111 | 1 << 15; break;
    default: s.eax = s.ebx = s.ecx = s.edx = 0;
    }
}
double jc2_ld80(uint32_t a) {
    uint64_t m = ld<uint64_t>(a); int e = ld<uint16_t>(a + 8);
    double v = (e & 0x7fff) == 0x7fff ? (m << 1 ? NAN : INFINITY) : ldexp((double)m, (e & 0x7fff) - 16383 - 63);
    return e >> 15 ? -v : v;
}
void jc2_st80(uint32_t a, double v) {
    uint16_t sg = signbit(v) ? 0x8000 : 0; uint64_t m = 0; int e = 0; v = fabs(v);
    if (v != v) m = 3ull << 62, e = 0x7fff; else if (isinf(v)) m = 1ull << 63, e = 0x7fff;
    else if (v) { m = (uint64_t)ldexp(frexp(v, &e), 64); e += 16382; }
    sto<uint64_t>(a, m); sto<uint16_t>(a + 8, sg | e);
}

// ---- guest heap: power-of-two-ish size classes over a bump region; 16-byte header holds the size ----
static std::mutex heap_m; static std::unordered_map<uint32_t, std::vector<uint32_t>> bins;
static uint32_t klass(uint32_t n) { if (n <= 16) return 16; int b = 31 - __builtin_clz(n - 1); uint32_t q = b > 4 ? 1u << (b - 2) : 16; return (n + q - 1) & ~(q - 1); }
uint32_t g_alloc(uint32_t n, uint32_t align) {
    if (n > 0x70000000) return 0;
    uint32_t c = klass(n + (align > 16 ? align : 0)), p;
    std::lock_guard l(heap_m); auto& b = bins[c];
    if (!b.empty()) p = b.back(), b.pop_back();
    else { if ((uint64_t)heap_top + c + 16 > HEAP_HI) return 0; p = heap_top + 16; heap_top += c + 16; }
    uint32_t u = align > 16 ? (p + align - 1) & ~(align - 1) : p;
    sto<uint32_t>(u - 16, n); sto<uint32_t>(u - 12, c); sto<uint32_t>(u - 8, p); sto<uint32_t>(u - 4, 0xa110c8ed);
    return u;
}
void g_free(uint32_t p) {
    if (!p) return;
    if (ld<uint32_t>(p - 4) != 0xa110c8ed) { static int n; if (n++ < 20) rt_log("heap: bad free of %08x (%08x)", p, ld<uint32_t>(p - 4)), rt_where(); return; }
    sto<uint32_t>(p - 4, 0xdeadf4ee);
    std::lock_guard l(heap_m); bins[ld<uint32_t>(p - 12)].push_back(ld<uint32_t>(p - 8));
}
uint32_t g_size(uint32_t p) { return ld<uint32_t>(p - 16); }
uint32_t g_str(const std::string& v) { uint32_t p = g_alloc(v.size() + 1); memcpy(G(p), v.c_str(), v.size() + 1); return p; }
uint32_t g_wstr(const std::string& v) { uint32_t p = g_alloc(2 * v.size() + 2); for (size_t k = 0; k <= v.size(); k++) sto<uint16_t>(p + 2 * k, k < v.size() ? (uint8_t)v[k] : 0); return p; }
std::string rt_wide(uint32_t a, int n) {
    std::string r;
    for (int k = 0; n < 0 || k < n; k++) { uint32_t c = ld<uint16_t>(a + 2 * k); if (!c && n < 0) break;
        if (c < 0x80) r += c; else if (c < 0x800) r += 0xc0 | c >> 6, r += 0x80 | (c & 63); else r += 0xe0 | c >> 12, r += 0x80 | (c >> 6 & 63), r += 0x80 | (c & 63); }
    return r;
}

// ---- threads and calls into the guest ----
Thread* rt_new_thread(uint32_t stack) {
    static std::atomic<uint32_t> ids{1000};
    Thread* t = new Thread{}; stack = std::max(stack, 0x200000u);
    uint32_t teb = g_alloc(0x1000, 4096); memset(G(teb), 0, 0x1000);
    t->tid = ids += 4; t->stack_lo = g_alloc(stack, 4096); t->errno_ptr = teb + 0xf00;
    Cpu& c = t->cpu; c.fs_base = teb; c.esp = t->stack_lo + stack - 64; c.fcw = 0x27f; c.mxcsr = 0x1f80; c.host = t;
    sto<uint32_t>(teb, 0xffffffff); sto<uint32_t>(teb + 4, t->stack_lo + stack); sto<uint32_t>(teb + 8, t->stack_lo); sto<uint32_t>(teb + 0x18, teb);
    sto<uint32_t>(teb + 0x24, t->tid);
    uint32_t dir = ld<uint32_t>(IMAGE + 0x3c) + IMAGE + 24 + 96 + 72, rva = ld<uint32_t>(dir);
    if (rva) {                                                // static TLS: a copy of the template for this thread
        uint32_t d = IMAGE + rva, lo = ld<uint32_t>(d), n = ld<uint32_t>(d + 4) - lo, z = ld<uint32_t>(d + 16), b = g_alloc(n + z + 16), arr = teb + 0xe00;
        memcpy(G(b), G(lo), n); memset(G(b + n), 0, z); sto<uint32_t>(arr, b); sto<uint32_t>(ld<uint32_t>(d + 8), 0); sto<uint32_t>(teb + 0x2c, arr);
    }
    std::lock_guard l(threads_m); threads.push_back(t); return t;
}
uint32_t rt_call(Cpu& s, uint32_t fn, std::initializer_list<uint32_t> args, bool cdecl_) {
    uint32_t sp = s.esp;
    for (auto a = args.end(); a != args.begin();) push(s, *--a);
    push(s, 0xfd000000); jc2_dispatch(s, fn);
    if (cdecl_) s.esp += 4 * args.size();
    if (s.esp != sp) { char b[99]; snprintf(b, 99, "stack off by %d after guest callback %08x", (int)(s.esp - sp), fn); rt_die(s, b); }
    return s.eax;
}

// ---- paths ----
// The game folder never changes, and asking an SD card is slow: each of its folders is listed once.
static const std::string* listed(const std::string& dir, const std::string& name) {
    static std::mutex m; static std::map<std::string, std::map<std::string, std::string>> all; std::lock_guard<std::mutex> l(m);
    auto low = [](std::string s) { for (char& c : s) c = tolower((unsigned char)c); return s; };
    auto i = all.find(dir);
    if (i == all.end()) { i = all.emplace(dir, std::map<std::string, std::string>()).first; if (DIR* d = opendir(dir.c_str())) { while (dirent* x = readdir(d)) i->second[low(x->d_name)] = x->d_name; closedir(d); } }
    auto n = i->second.find(low(name)); return n == i->second.end() ? nullptr : &n->second;
}
static std::string nocase(std::string root, const std::string& rel, bool fixed, bool stop) {       // resolve each component ignoring case; stop: at the first that is missing
    size_t p = 0;
    while (p < rel.size()) {
        size_t e = rel.find('/', p); if (e == std::string::npos) e = rel.size();
        std::string c = rel.substr(p, e - p); p = e + 1;
        if (c.empty() || c == ".") continue;
        std::string t = root + "/" + c;
        if (fixed) { const std::string* n = listed(root, c); if (!n) return t + rel.substr(std::min(e, rel.size())); root += "/" + *n; continue; }
        if (access(t.c_str(), F_OK)) { bool found = false; if (DIR* d = opendir(root.c_str())) { while (dirent* x = readdir(d)) if (!strcasecmp(x->d_name, c.c_str())) { t = root + "/" + x->d_name; found = true; break; } closedir(d); } if (!found && stop) return t + rel.substr(std::min(e, rel.size())); }
        root = t;
    }
    return root;
}
static std::string find_path(const std::string& g, bool write, bool game_only) {
    std::string r = g; std::replace(r.begin(), r.end(), '\\', '/');
    if (!strncasecmp(r.c_str(), "c:/jc2", 6)) r = r.substr(6);
    else if (r.size() > 1 && r[1] == ':') r = "/drive_" + std::string(1, tolower(r[0])) + r.substr(2);
    if (("/" + r + "/").find("/../") != std::string::npos) { rt_log("path: refusing '%s'", g.c_str()); return "/nonexistent"; }
    if (game_only) return nocase(rt_game, r, true, true);
    std::string u = nocase(rt_user, r, false, !write);
    if (write) { for (size_t p = rt_user.size() + 1; (p = u.find('/', p)) != std::string::npos; p++) os_mkdir(u.substr(0, p).c_str()); return u; }
    return access(u.c_str(), F_OK) == 0 ? u : nocase(rt_game, r, true, true);
}
std::string rt_path(const std::string& g, bool write) { return find_path(g, write, false); }
std::string rt_game_path(const std::string& g) { return find_path(g, false, true); }

static void crash(const char* what, uint64_t a) {
    jc2_enter();
    char b[160]; if (a - JC2_BASE < 1ull << 32) snprintf(b, 160, "%s at guest address %08x", what, (uint32_t)(a - JC2_BASE)); else snprintf(b, 160, "%s at host address %llx", what, (unsigned long long)a);
    if (self) rt_die(self->cpu, b);
    fprintf(stderr, "%s\n", b); os_exit(4);
}

struct Module { std::string file; uint32_t base, crc; };
static std::vector<Module>& modules() { static std::vector<Module> m; return m; }
void rt_module(const char* file, uint32_t base, uint32_t crc) { modules().push_back({file, base, crc}); }
static std::map<std::string, uint32_t> exports;               // "dll!name" of the recompiled DLLs
static int missing, total;
uint32_t rt_export(const std::string& name) { auto i = exports.find(name); return i == exports.end() ? 0 : i->second; }

// Put a PE file at its place in guest memory. Returns the entry point, or 0.
static uint32_t load(const std::string& file, uint32_t base, uint32_t want) {
    FILE* f = fopen((rt_game + "/" + file).c_str(), "rb");
    if (!f) return perror(file.c_str()), 0;
    std::vector<uint8_t> d; fseek(f, 0, SEEK_END); d.resize(ftell(f)); rewind(f);
    size_t got = fread(d.data(), 1, d.size(), f); fclose(f);
    if (got != d.size() || got < 0x1000) return 0;
    auto u32 = [&](size_t o) { uint32_t v; memcpy(&v, &d[o], 4); return v; };
    uint32_t T[256]; for (uint32_t k = 0; k < 256; k++) { uint32_t c = k; for (int j = 0; j < 8; j++) c = c >> 1 ^ (c & 1 ? 0xedb88320 : 0); T[k] = c; }
    uint32_t crc = ~0u; for (uint8_t b : d) crc = T[(crc ^ b) & 255] ^ crc >> 8;
    if (~crc != want) return fprintf(stderr, "this %s is not the one the code was recompiled from\n", file.c_str()), 0;
    uint32_t pe = u32(0x3c), opt = pe + 24, n = u32(pe + 6) & 0xffff, sec = opt + (u32(pe + 20) & 0xffff), delta = base - u32(opt + 28);
    memcpy(G(base), d.data(), 0x1000);
    for (uint32_t k = 0; k < n; k++) { uint32_t p = sec + 40 * k; memcpy(G(base + u32(p + 12)), &d[u32(p + 20)], std::min<size_t>(u32(p + 16), d.size() - u32(p + 20))); }
    if (delta) for (uint32_t p = base + u32(opt + 136), end = p + u32(opt + 140); p < end; p += ld<uint32_t>(p + 4))
        for (uint32_t k = 8; k < ld<uint32_t>(p + 4); k += 2) { uint32_t e = ld<uint16_t>(p + k), t = base + ld<uint32_t>(p) + (e & 0xfff); if (e >> 12 == 3) sto<uint32_t>(t, ld<uint32_t>(t) + delta); }
    if (uint32_t e = u32(opt + 96)) {
        std::string dll = file.substr(0, file.rfind('.')); for (char& c : dll) c = tolower(c);
        e += base; for (uint32_t k = 0; k < ld<uint32_t>(e + 20); k++) if (uint32_t f = ld<uint32_t>(base + ld<uint32_t>(e + 28) + 4 * k)) exports[dll + "!#" + std::to_string(ld<uint32_t>(e + 16) + k)] = base + f;
        for (uint32_t k = 0; k < ld<uint32_t>(e + 24); k++) exports[dll + "!" + cs(base + ld<uint32_t>(base + ld<uint32_t>(e + 32) + 4 * k))] = base + ld<uint32_t>(base + ld<uint32_t>(e + 28) + 4 * ld<uint16_t>(base + ld<uint32_t>(e + 36) + 2 * k));
    }
    return base + u32(opt + 16);
}

// Connect the imports of a loaded file
static void bind(uint32_t base) {
    uint32_t dir = ld<uint32_t>(base + ld<uint32_t>(base + 0x3c) + 24 + 104);
    if (dir) for (uint32_t i = base + dir; ld<uint32_t>(i + 12); i += 20) {
        std::string dll = cs(base + ld<uint32_t>(i + 12)); for (char& c : dll) c = tolower(c);
        dll = dll.substr(0, dll.rfind('.'));
        for (uint32_t t = base + ld<uint32_t>(i + 16); uint32_t v = ld<uint32_t>(t); t += 4) {
            std::string nm = dll + "!" + (v >> 31 ? "#" + std::to_string(v & 0xffff) : std::string(cs(base + v + 2)));
            total++;
            if (uint32_t p = rt_data(nm)) { sto<uint32_t>(t, p); continue; }
            if (base == IMAGE && rt_has("wrap:" + nm)) { sto<uint32_t>(t, rt_proc("wrap:" + nm)); continue; }      // a host function in front of a DLL's
            if (auto x = exports.find(nm); x != exports.end()) { sto<uint32_t>(t, x->second); continue; }
            if (!rt_has(nm)) { missing++; if (trace) rt_log("no import %s at %x", nm.c_str(), t); }
            sto<uint32_t>(t, rt_proc(nm));
        }
    }
}

// jc2.ini in the program's folder: "name = value" lines. `handheld` and `docked` are the game's options for either mode, names
// that begin with JC2_ stand for the environment variables of the PC version.
static std::map<std::string, std::string> read_ini(const std::string& file) {
    std::map<std::string, std::string> v; FILE* f = fopen(file.c_str(), "r"); if (!f) return v;
    char b[1024]; auto trim = [](std::string s) { size_t a = s.find_first_not_of(" \t\r\n"), e = s.find_last_not_of(" \t\r\n"); return a == std::string::npos ? std::string() : s.substr(a, e - a + 1); };
    while (fgets(b, sizeof b, f)) { std::string l = trim(b); size_t e = l.find('='); if (l.empty() || l[0] == '#' || e == std::string::npos) continue; v[trim(l.substr(0, e))] = trim(l.substr(e + 1)); }
    fclose(f); return v;
}
static int game() {
    os_mkdir(rt_user.c_str()); os_mkdir((rt_user + "/Documents").c_str());
#ifdef __aarch64__
    jc2_mem_at = (uint8_t*)os_map(HEAP_HI + 0x100000ull); jc2_enter(); if (!jc2_mem) return rt_log("Not enough memory. Hold R while you start a game to open the homebrew menu, not the album."), 2;
#else
    if (!os_map_at(JC2_BASE, 1ull << 32)) return fprintf(stderr, "cannot reserve the 4 GB of guest memory\n"), 2;
#endif
    os_no_access(JC2_BASE, 0x10000);                         // null pointers fault, as on Windows
#ifndef __aarch64__
    os_no_access(JC2_BASE + HEAP_HI + 0x100000ull, (1ull << 32) - HEAP_HI - 0x100000ull);      // what is not there on ARM must not work here either
#endif
    if (const char* p = getenv("JC2_PROF")) os_profile(p);
    std::vector<std::pair<uint32_t, uint32_t>> start;
    std::sort(modules().begin(), modules().end(), [](auto& a, auto& b) { return a.base < b.base; });       // fmodex before fmod_event, which uses it
    for (auto& m : modules()) { uint32_t e = load(m.file, m.base, m.crc); if (!e) return 2; start.push_back({m.base, e}); }
    uint32_t entry = load("JustCause2.exe", IMAGE, jc2_exe_crc); if (!entry) return 2;
    for (auto& m : start) bind(m.first);
    bind(IMAGE);
    os_on_crash(crash);
    rt_log("loaded; %d of %d imports implemented", total - missing, total);
    self = rt_new_thread(0x800000); Cpu& s = self->cpu;
    for (auto& m : start) if (!rt_call(s, m.second, {m.first, 1, 0})) return fprintf(stderr, "a DLL failed to start\n"), 2;       // DllMain(attach)
    if (const char* e = getenv("JC2_WAITS")) count_waits = atoi(e);
    if (const char* e = getenv("JC2_SHAKE"); e && atoi(e) > 0) os_shake_start(atoi(e)), rt_log("timing is disturbed on purpose, %d", atoi(e));
    rt_starting = false; watch(); if (const char* e = getenv("JC2_RECORD"); e && atoi(e)) record(rt_user + "/trace.log");
    push(s, 0xfd000000);
    jc2_dispatch(s, entry);
    rt_log("the game returned %u", s.eax);
    return 0;
}

#include "plat.h"
#include "window.h"
#include "dock.h"
#ifdef _WIN32
static void setenv(const char* k, const char* v, int) { _putenv_s(k, v); }
#endif
// The size the game draws at follows what the GPU can do in 60 frames a second: STEPS steps from the size in the options down to a
// lowest height. Only the GPU's own time counts, as a smaller picture does not help the CPU. The steps found are kept for the next start.
// The limits below were tried on the GPU times of a console session: half the late frames of the rule before (4 seconds over the
// limit to go down, 20 or more under it to go up), at the same size on average.
static std::string options[2];                                // of the game: handheld, docked
static const int STEPS = 6;
struct Adapt { bool on = false; int mode = 0, step[2] = {}, frames = 0, slow = 0, fast = 0, need = 5, since_up = 1000; double sum = 0, part = 0, scale = 1; std::mutex m; std::atomic<bool> waits{false}; };
static Adapt& ad = *new Adapt;
static int option(const std::string& a, const char* k) { size_t p = a.find(k); return p == std::string::npos ? 0 : atoi(a.c_str() + p + strlen(k)); }
static bool size_at(int mode, int step, int& w, int& h) {     // false: there is no such step
    int fw = option(options[mode], "/width="), fh = option(options[mode], "/height="); w = fw; h = fh; if (!fw || !fh || step < 0 || step > STEPS) return false;
    const char* e = getenv(mode ? "JC2_MIN_DOCKED" : "JC2_MIN_HANDHELD"); int low = std::min(fh, e ? atoi(e) : 720); if (low < 360) low = std::min(fh, 360);
    h = (fh - (fh - low) * step / STEPS) & ~1; w = (fw * h / fh + 4) & ~7; return !step || low < fh;
}
static std::string sizes() { std::string r; for (int m = 0; m < 2; m++) for (int k = 0; k <= STEPS; k++) { int w, h; size_at(m, k, w, h); r += std::to_string(h) + "_"; } return r; }      // steps kept under other settings do not count
static void take_size(const char* why) {                      // the game is told that its window has another size
    int w, h; if (!size_at(ad.mode, ad.step[ad.mode], w, h)) return;
    if (!ad.waits) rt_log("%s: drawing at %dx%d", why, w, h), win_message(5, 0, w | h << 16);      // otherwise the size goes with the options
    ad.frames = -30; ad.sum = ad.part = 0; ad.slow = ad.fast = 0;
    if (ad.on) if (FILE* f = fopen((rt_user + "/size.txt").c_str(), "w")) { fprintf(f, "%d %d %s\n", ad.step[0], ad.step[1], sizes().c_str()); fclose(f); }
}
void rt_gpu_time(double ms) {                                 // from the renderer, for each frame of play
    if (!ad.on || rt_loading()) return;
    std::lock_guard l(ad.m); if (++ad.frames <= 0) return;
    ad.sum += ms * ad.scale; ad.part += ms * ad.scale; if (ad.frames % 30) return;
    double avg = ad.part / 30; ad.part = 0; bool much = avg > 17.2, whole = ad.frames >= 120; if (!much && !whole) return;          // far too slow for half a second: do not wait for more
    if (!much) avg = ad.sum / ad.frames;
    if (whole) ad.since_up++;
    ad.frames = 0; ad.sum = 0; int& st = ad.step[ad.mode], w, h, w2, h2; size_at(ad.mode, st, w, h);
    auto at_size = [&] { return avg * (.25 + .75 * w2 * h2 / ((double)w * h)); };      // a quarter of the time does not depend on the size: 2560x1440 to 2136x1200 took it to .77
    ad.slow = avg > 15.2 ? ad.slow + 1 : 0; char b[80]; snprintf(b, sizeof b, "GPU at %.1f ms a frame", avg);
    if ((much || ad.slow >= 2) && size_at(ad.mode, st + 1, w2, h2)) {
        do st++; while (at_size() > 14.8 && size_at(ad.mode, st + 1, w2, h2));
        if (ad.since_up < 30) ad.need = std::min(ad.need * 2, 30);       // it had just been raised: wait longer the next time
        return take_size(b);
    }
    ad.fast = st && size_at(ad.mode, st - 1, w2, h2) && at_size() < 13.9 ? ad.fast + 1 : std::max(0, ad.fast - 1);
    if (ad.fast >= ad.need) { st--; ad.since_up = 0; take_size(b); }
}
// Docked or undocked while playing: the game's thread takes the options and the size when it is between two frames (dock.cpp). Only the last of quick changes counts
void rt_docked(bool on) { std::lock_guard l(ad.m); ad.mode = on; rt_log("now %s", on ? "docked" : "handheld"); if (!options[on].empty()) ad.waits = true; take_size("new screen"); }
bool dock_waits() { return ad.waits; }
std::string dock_take(int& w, int& h) { std::lock_guard l(ad.m); ad.waits = false; ad.frames = -30; if (!size_at(ad.mode, ad.step[ad.mode], w, h)) w = h = 0; return options[ad.mode]; }
std::string dock_options(int mode) { return options[mode]; }
int dock_samples(int mode) { return option(options[mode], "/msaa="); }
std::string dock_now() { std::lock_guard l(ad.m); return options[ad.mode]; }
static void start_options() {                                 // JC2_ARGS for the mode the console is in, at the size it held last time
    if (const char* e = getenv("JC2_ADAPT")) ad.on = atoi(e);
    if (const char* e = getenv("JC2_GPUSCALE")) ad.scale = atof(e);      // for testing: as if the GPU were so many times slower
    if (ad.on) if (FILE* f = fopen((rt_user + "/size.txt").c_str(), "r")) { int a, b, w, h; char s[256]; if (fscanf(f, "%d %d %255s", &a, &b, s) == 3 && s == sizes() && size_at(0, a, w, h) && size_at(1, b, w, h)) ad.step[0] = a, ad.step[1] = b; fclose(f); }
    std::string args = options[ad.mode]; int w, h; if (args.empty()) return;
    if (size_at(ad.mode, ad.step[ad.mode], w, h)) for (auto [k, v] : {std::pair<const char*, int>{"/width=", w}, {"/height=", h}, {"/widthFS=", w}, {"/heightFS=", h}})
        if (size_t p = args.find(k); p != std::string::npos) { size_t e = args.find(' ', p); args.replace(p, (e == std::string::npos ? args.size() : e) - p, k + std::to_string(v)); }
    setenv("JC2_ARGS", args.c_str(), 1); rt_log("%s, options: %s", ad.mode ? "docked" : "handheld", args.c_str());
}
#ifdef __SWITCH2__
int main(int, char** argv) {                                  // jc2.nro, jc2.ini, game/ and user/ share a folder
    std::string dir = argv && argv[0] ? argv[0] : "sdmc:/switch/jc2/jc2.nro"; dir = dir.substr(0, dir.rfind('/'));
    os_mkdir((dir + "/logs").c_str()); os_mkdir((dir + "/user").c_str()); starts_file = dir + "/user/starts.txt"; if (FILE* f = fopen(starts_file.c_str(), "r")) { int list = 0; char b[32] = "-"; if (fscanf(f, "%d %d %d %d %31s", &starts_all, &starts_bad, &list, &starts_less, b) < 2) starts_all = starts_bad = 0; if (list != STARTS) starts_bad = starts_less = 0; else starts_proven = b; fclose(f); }
    for (auto [from, to] : {std::pair<const char*, const char*>{"/jc2.log", "_log.txt"}, {"/user/trace.log", "_trace.txt"}}) { std::string t = dir + "/logs/" + std::to_string(starts_all % 10) + to; unlink(t.c_str()); rename((dir + from).c_str(), t.c_str()); }      // those of the last ten starts are kept
    freopen((dir + "/jc2.log").c_str(), "w", stderr); setvbuf(stderr, nullptr, _IOFBF, 1 << 16); os_log_file((dir + "/jc2.log").c_str());
    std::set_terminate([] { try { if (auto e = std::current_exception()) std::rethrow_exception(e); } catch (const std::exception& e) { fprintf(stderr, "exception: %s\n", e.what()); } catch (...) {} abort(); });
    rt_log("Just Cause 2 for Switch 2, built " __DATE__ " " __TIME__ "; folder %s", dir.c_str());
    os_init(); rt_game = dir + "/game"; rt_user = dir + "/user"; auto ini = read_ini(dir + "/jc2.ini");
    setenv("JC2_RECORD", "0", 1); setenv("JC2_ISOLATE", "0", 1); setenv("JC2_PIPELINES", (dir + "/known.bin").c_str(), 1);      // unless jc2.ini says otherwise
    for (auto& v : ini) if (!v.first.compare(0, 4, "JC2_")) setenv(v.first.c_str(), v.second.c_str(), 1);
    os_mkdir(rt_user.c_str()); options[0] = ini["handheld"]; options[1] = ini["docked"]; ad.mode = plat_docked(); start_options();
    // After a start that ended within two minutes without being closed: from then on without the motion sensor, the mouse and the newer ways of drawing, and
    // after another such one without what earlier play has saved for the graphics too (the list of pipelines and the driver's cache). So two starts tell
    // whether the program or the saved data is at fault. What was left out stays so until user/starts.txt is removed
    if (starts_bad) starts_less = std::min(starts_less + 1, 2);
    if (starts_less) setenv("JC2_GYRO", "off", 1), setenv("JC2_MOUSE", "off", 1), rt_log("an earlier start ended early: this one is without motion sensor, mouse and the newer ways of drawing%s", starts_less > 1 ? ", and without saved pipelines and the driver's cache" : "");
    if (starts_less) for (const char* k : {"JC2_ZCULL", "JC2_EXACT", "JC2_MERGE", "JC2_FORESEEN"}) setenv(k, "0", 1);
    if (const char* e = getenv("JC2_FORESEEN"); e && atoi(e)) setenv("JC2_FORESEEN", (dir + "/foreseen.bin").c_str(), 1); else unsetenv("JC2_FORESEEN");
    if (starts_less > 1) setenv("JC2_NOMAKERS", "1", 1), setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
    if (starts_proven != BUILD && !atoi(getenv("JC2_RECORD"))) setenv("JC2_RECORD", "1", 1);      // until this build has run well once
    rt_log("start %d, %d before it ended early, recorder %s", starts_all, starts_bad, getenv("JC2_RECORD"));
    const int isolate = atoi(getenv("JC2_ISOLATE")); if (starts_bad && isolate) setenv("JC2_STEPS", "1", 1), setenv("NVK_DEBUG", "errors", 1), rt_log("%d starts ended early: each graphics step is logged", starts_bad);
    if (starts_bad && isolate > 1) {
        // Ruled out by earlier starts: sound, pipelines in the background, further cores, the size of memory blocks, texture contents, the driver's way of copying and compression
        static const char* const what[][2] = {{"JC2_TRACE_FROM", "Music_Common"}, {"JC2_NOTEX", "1"}, {"JC2_NODRAW", "1"}, {"JC2_NOPRESENT", "1"}};
        int k = starts_bad % 6; for (int j = 0; j < 4; j++) if (k == j + 1 || (k == 5 && j)) setenv(what[j][0], what[j][1], 1), rt_log("%d starts ended early: this one is with %s=%s", starts_bad, what[j][0], what[j][1]);
    }
    if (getenv("JC2_TRACE_FROM")) trace = true;
    starts_all++; starts_bad++; starts_save();
    rt_log("starting"); rt_thread([] { int code = game(); rt_left(code); os_exit(code); });
    for (int k = 0;; k++) { std::this_thread::sleep_for(std::chrono::seconds(1)); if (k == 120) starts_good(), rt_log("two minutes without a stop"); }
}
#else
int main(int argc, char** argv) {
    os_init();
    if (argc < 3) return fprintf(stderr, "usage: jc2 <game folder> <user folder> [-trace]\n"), 2;
    rt_game = argv[1]; rt_user = argv[2]; trace = argc > 3 && !strcmp(argv[3], "-trace");
    if (const char *e = getenv("JC2_ARGS"), *d = getenv("JC2_ARGS_DOCKED"); e && (d || getenv("JC2_ADAPT"))) options[0] = e, options[1] = d ? d : e, ad.mode = plat_docked(), start_options();      // JC2_ARGS_DOCKED: for testing, see "dock" in window.cpp
#ifdef __aarch64__
    rt_thread([] { os_exit(game()); }); for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));       // the main thread's stack is small
#else
    return game();
#endif
}
#endif
