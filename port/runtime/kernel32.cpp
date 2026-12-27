// KERNEL32: handles, files, threads, synchronisation, time.
#include "rt.h"
#include "os.h"
#include <algorithm>
#include <chrono>
#include <dirent.h>
#include <set>
#include <fcntl.h>
#include <map>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <strings.h>
#include <sys/stat.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>
uint32_t rt_proc(const std::string& name);
static const int SPIN = 300;                                // looks this often before a waiting thread goes to sleep
bool rt_has(const std::string& name);

enum Kind { EVENT, SEMAPHORE, MUTEX, THREAD, FILE_, MAPPING };
struct Obj { Kind k; bool manual = false; int count = 0, max = 0; uint32_t owner = 0, code = 259, start = 0, param = 0; int fd = -1, suspended = 0; bool writes = false; bool started = false; Thread* t = nullptr; std::string name; std::vector<struct Waiter*> waiters; ~Obj() { if (fd >= 0) close(fd); if (writes) rt_writing--; } };
typedef std::shared_ptr<Obj> P;
static HostLock m;                                                 // guards the state of all objects; held only for a moment, sleeping is per thread
static std::vector<P> handles; static std::vector<uint32_t> free_h;
static P* slot(uint32_t h) { uint32_t k = (h - 0x104) / 4; return h >= 0x104 && !(h & 3) && k < handles.size() && handles[k] ? &handles[k] : nullptr; }
static uint32_t put(P o) { if (free_h.size() < 1000) { handles.push_back(o); return 0x100 + 4 * handles.size(); } uint32_t h = free_h.front(); free_h.erase(free_h.begin()); handles[(h - 0x104) / 4] = o; return h; }
static uint32_t add(P o) { std::lock_guard l(m); return put(o); }
static P get(uint32_t h) { std::lock_guard l(m); P* p = slot(h); return p ? *p : nullptr; }
#define F(n) static void n(Cpu& s)
static void fail(uint32_t e) { self->last_error = e; }

static uint32_t named(Kind k, uint32_t name, P o) {             // named objects are shared within the process
    if (name) { std::string n = cs(name); std::lock_guard l(m); for (P& h : handles) if (h && h->k == k && h->name == n) { fail(183); P same = h; return put(same); } o->name = n; }
    fail(0); return add(o);
}
F(CreateEventA) { P o = std::make_shared<Obj>(Obj{EVENT}); o->manual = ARG(1); o->count = ARG(2) != 0; RET(4, named(EVENT, ARG(3), o)); }
F(CreateSemaphoreA) { P o = std::make_shared<Obj>(Obj{SEMAPHORE}); o->count = ARG(1); o->max = ARG(2); RET(4, named(SEMAPHORE, ARG(3), o)); }
F(CreateMutexA) { P o = std::make_shared<Obj>(Obj{MUTEX}); if (ARG(1)) o->owner = self->tid, o->count = 1; RET(3, named(MUTEX, ARG(2), o)); }

static bool ready(Obj& o, uint32_t tid) { return o.k == MUTEX ? !o.owner || o.owner == tid : o.k == THREAD ? o.code != 259 : o.count > 0; }
static void take(Obj& o, uint32_t tid) { if (o.k == MUTEX) o.owner = tid, o.count++; else if (o.k == SEMAPHORE || (o.k == EVENT && !o.manual)) o.count -= o.k == SEMAPHORE ? 1 : o.count; }
struct Waiter {                                                // one sleeping thread and what it waits for
    P* os; uint32_t n, tid; bool all; uint32_t r = 258, done = 0;
    bool test() {
        if (all) { for (uint32_t k = 0; k < n; k++) if (!ready(*os[k], tid)) return false; for (uint32_t k = 0; k < n; k++) take(*os[k], tid); r = 0; return true; }
        for (uint32_t k = 0; k < n; k++) if (ready(*os[k], tid)) { take(*os[k], tid); r = k; return true; }
        return false;
    }
    void leave() { for (uint32_t k = 0; k < n; k++) std::erase(os[k]->waiters, this); }
};
static void changed(Obj& o) {                                  // with m held: hands the object to those who wait for it, in order
    for (size_t k = 0; k < o.waiters.size();) {
        Waiter* w = o.waiters[k]; if (!ready(o, w->tid)) return;
        if (w->test()) { w->leave(); __atomic_store_n(&w->done, 1u, __ATOMIC_RELEASE); os_wake(&w->done, false); } else k++;     // w's stack stays valid: it takes m before it returns
    }
}
static uint32_t wait(const uint32_t* hs, uint32_t n, bool all, uint32_t ms) {
    P os[64]; if (n > 64) return fail(87), ~0u;
    os_shake();
    Waiter w{os, n, self->tid, all}; m.lock();
    for (uint32_t k = 0; k < n; k++) { P* p = slot(hs[k]); if (!p) { m.unlock(); return fail(6), ~0u; } os[k] = *p; }
    if (w.test() || !ms) { m.unlock(); return w.r; }
    for (uint32_t k = 0; k < n; k++) os[k]->waiters.push_back(&w);
    m.unlock();
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    for (int k = 0; k < SPIN && !__atomic_load_n(&w.done, __ATOMIC_ACQUIRE); k++) os_pause();
    while (!__atomic_load_n(&w.done, __ATOMIC_ACQUIRE)) {
        int64_t left = -1;
        if (ms != ~0u) { left = std::chrono::ceil<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count(); if (left <= 0) break; }
        os_wait(&w.done, 0, left);
    }
    std::lock_guard l(m); if (!w.done) w.leave(); return w.r;
}
F(SetEvent) { os_shake(); std::lock_guard l(m); P* p = slot(ARG(0)); if (p) (*p)->count = 1, changed(**p); RET(1, p != nullptr); }
F(ResetEvent) { os_shake(); std::lock_guard l(m); P* p = slot(ARG(0)); if (p) (*p)->count = 0; RET(1, p != nullptr); }
F(ReleaseSemaphore) { std::lock_guard l(m); P* p = slot(ARG(0)); if (!p || (*p)->count + (int)ARG(1) > (*p)->max) RET(3, 0); if (ARG(2)) sto<int>(ARG(2), (*p)->count); (*p)->count += ARG(1); changed(**p); RET(3, 1); }
F(ReleaseMutex) { std::lock_guard l(m); P* p = slot(ARG(0)); if (!p || (*p)->owner != self->tid) RET(1, 0); if (!--(*p)->count) (*p)->owner = 0, changed(**p); RET(1, 1); }
F(CloseHandle) { P o; std::lock_guard l(m); P* p = slot(ARG(0)); if (p) o = std::move(*p), *p = nullptr, free_h.push_back(ARG(0)); RET(1, p != nullptr); }
F(WaitForSingleObject) { uint32_t h = ARG(0); RET(2, wait(&h, 1, true, ARG(1))); }
F(WaitForMultipleObjects) { uint32_t h[64], n = ARG(0); if (n <= 64) memcpy(h, G(ARG(1)), 4 * n); RET(4, wait(h, n, ARG(2), ARG(3))); }

// ---- critical sections: the recursive lock lives in the guest structure {.., lock count, recursion, owner, the Lock word} ----
F(InitCS) { memset(G(ARG(0)), 0, 24); sto<int>(ARG(0) + 4, -1); RET(1, 0); } F(InitCSS) { memset(G(ARG(0)), 0, 24); sto<int>(ARG(0) + 4, -1); RET(2, 1); }
static uint32_t& at(uint32_t a) { return *(uint32_t*)G(a); }
static bool enter(uint32_t c, uint32_t me, bool block) {
    if (__atomic_load_n(&at(c + 12), __ATOMIC_RELAXED) != me) {
        if (block) os_lock(&at(c + 16)); else if (!os_trylock(&at(c + 16))) return false;
        __atomic_store_n(&at(c + 12), me, __ATOMIC_RELAXED);
    }
    at(c + 8)++; return true;
}
F(EnterCS) { enter(ARG(0), ((Thread*)s.host)->tid, true); RET(1, 0); } F(TryEnterCS) { RET(1, enter(ARG(0), ((Thread*)s.host)->tid, false)); }
F(LeaveCS) { uint32_t c = ARG(0); if (!--at(c + 8)) { __atomic_store_n(&at(c + 12), 0u, __ATOMIC_RELAXED); os_unlock(&at(c + 16)); } RET(1, 0); }
F(DeleteCS) { RET(1, 0); }

// ---- threads ----
static void run(P o) {
    os_shake(); self = o->t; Cpu& c = self->cpu;
    for (uint32_t v : {o->param, 0xfd000000u}) c.esp -= 4, sto<uint32_t>(c.esp, v); jc2_dispatch(c, o->start); uint32_t r = c.eax;      // the stack is not checked: one of the game's thread functions leaves its argument there
    std::lock_guard l(m); o->code = r; changed(*o);
}
static void launch(P o) { o->started = true; rt_thread([o] { run(o); }); }
F(CreateThread) {
    P o = std::make_shared<Obj>(Obj{THREAD}); o->start = ARG(2); o->param = ARG(3); o->t = rt_new_thread(ARG(1)); o->suspended = ARG(4) >> 2 & 1;
    rt_log("thread %u: start %08x param %08x%s", o->t->tid, o->start, o->param, o->suspended ? " (suspended)" : "");
    if (ARG(5)) sto<uint32_t>(ARG(5), o->t->tid);
    uint32_t h = add(o); if (!o->suspended) launch(o); RET(6, h);
}
F(ResumeThread) { P o = get(ARG(0)); if (!o || o->k != THREAD) RET(1, -1); int n = o->suspended; if (n) { o->suspended = 0; if (!o->started) launch(o); } RET(1, n); }
F(GetExitCodeThread) { P o = get(ARG(0)); if (!o) RET(2, 0); sto<uint32_t>(ARG(1), o->code); RET(2, 1); }
F(GetCurrentThreadId) { RET(0, self->tid); }
static std::mutex tls_m; static bool tls_used[1088];
F(TlsAlloc) { std::lock_guard l(tls_m); for (int k = 1; k < 1088; k++) if (!tls_used[k]) { tls_used[k] = true; RET(0, k); } RET(0, -1); }
F(TlsFree) { std::lock_guard l(tls_m); if (ARG(0) < 1088) tls_used[ARG(0)] = false; RET(1, 1); }
F(TlsGetValue) { uint32_t k = ARG(0); fail(0); RET(1, k < 1088 ? self->tls[k] : 0); } F(TlsSetValue) { uint32_t k = ARG(0); if (k < 1088) self->tls[k] = ARG(1); RET(2, k < 1088); }
F(Sleep_) { if (uint32_t n = ARG(0)) std::this_thread::sleep_for(std::chrono::milliseconds(n)); else os_yield(); RET(1, 0); }
struct Apc { uint32_t fn, err, n, ov; };
static thread_local std::vector<Apc> apcs;                    // completed ReadFileEx calls, delivered in an alertable wait
static bool deliver(Cpu& s) { auto q = std::move(apcs); apcs.clear(); for (auto& a : q) rt_call(s, a.fn, {a.err, a.n, a.ov}); return !q.empty(); }
F(SleepEx_) { uint32_t n = ARG(0); if (ARG(1) && deliver(s)) RET(2, 192); std::this_thread::sleep_for(std::chrono::milliseconds(n)); RET(2, 0); }
F(IInc) { os_shake(); RET(1, axadd<uint32_t>(ARG(0), 1) + 1); } F(IDec) { os_shake(); RET(1, axadd<uint32_t>(ARG(0), ~0u) - 1); } F(IXchg) { os_shake(); RET(2, axchg<uint32_t>(ARG(0), ARG(1))); }
F(IAdd) { os_shake(); RET(2, axadd<uint32_t>(ARG(0), ARG(1))); } F(ICas) { os_shake(); RET(3, acas<uint32_t>(ARG(0), ARG(2), ARG(1))); }

// ---- files ----
static int64_t now_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static std::atomic<int64_t> read_at{-1000};
bool rt_loading() { return now_ms() - read_at < 250; }
static uint32_t open_(const std::string& p, uint32_t acc, uint32_t disp) {
    bool w = acc & 0x50000000 || acc & 2; int fl = w ? O_RDWR : O_RDONLY;
    fl |= disp == 1 ? O_CREAT | O_EXCL : disp == 2 ? O_CREAT | O_TRUNC : disp == 4 ? O_CREAT : disp == 5 ? O_TRUNC : 0;
    int fd = open(rt_path(p, w).c_str(), fl | O_CLOEXEC | O_BINARY, 0644); struct stat st;
    rt_log("CreateFile %s%s%s", p.c_str(), w ? " (write)" : "", fd < 0 ? " failed" : "");
    if (fd >= 0 && !fstat(fd, &st) && S_ISDIR(st.st_mode)) close(fd), fd = -1;
    if (fd < 0) return fail(2), ~0u;
    P o = std::make_shared<Obj>(Obj{FILE_}); o->fd = fd; if (w) o->writes = true, rt_writing++; fail(0); return add(o);
}
F(CreateFileA) { RET(7, open_(cs(ARG(0)), ARG(1), ARG(4))); } F(CreateFileW) { RET(7, open_(rt_wide(ARG(0)), ARG(1), ARG(4))); }
F(ReadFile) { P o = get(ARG(0)); uint32_t ov = ARG(4); if (!o) RET(5, 0); ssize_t n = ov ? os_read_at(o->fd, G(ARG(1)), ARG(2), ld<uint32_t>(ov + 8) | (uint64_t)ld<uint32_t>(ov + 12) << 32) : read(o->fd, G(ARG(1)), ARG(2)); if (ARG(3)) sto<uint32_t>(ARG(3), std::max<ssize_t>(n, 0)); if (ov) sto<uint32_t>(ov, 0), sto<uint32_t>(ov + 4, std::max<ssize_t>(n, 0)); RET(5, n >= 0); }
F(WriteFile) { P o = get(ARG(0)); if (!o) RET(5, 0); ssize_t n = write(o->fd, G(ARG(1)), ARG(2)); if (ARG(3)) sto<uint32_t>(ARG(3), std::max<ssize_t>(n, 0)); RET(5, n >= 0); }
F(GetFileSize) { P o = get(ARG(0)); struct stat st; if (!o || fstat(o->fd, &st)) RET(2, -1); if (ARG(1)) sto<uint32_t>(ARG(1), st.st_size >> 32); fail(0); RET(2, st.st_size); }
F(GetFileAttributesA) { struct stat st; if (stat(rt_path(cs(ARG(0)), false).c_str(), &st)) { fail(2); RET(1, -1); } RET(1, S_ISDIR(st.st_mode) ? 16 : 128); }

// ---- process, modules, time ----
static uint32_t puts_(uint32_t d, uint32_t n, const std::string& v, bool w) { if (n <= v.size()) return v.size() + 1; for (size_t k = 0; k <= v.size(); k++) { uint8_t c = k < v.size() ? v[k] : 0; if (w) sto<uint16_t>(d + 2 * k, c); else sto<uint8_t>(d + k, c); } return v.size(); }
static const char *EXE = "C:\\JC2\\JustCause2.exe", *DIR_ = "C:\\JC2";
F(GetModuleFileNameA) { RET(3, puts_(ARG(1), ARG(2), EXE, false)); } F(GetModuleFileNameW) { RET(3, puts_(ARG(1), ARG(2), EXE, true)); }
F(GetCurrentDirectoryA) { RET(2, puts_(ARG(1), ARG(0), DIR_, false)); } F(GetCurrentDirectoryW) { RET(2, puts_(ARG(1), ARG(0), DIR_, true)); }
static std::string line() { const char* a = getenv("JC2_ARGS"); return std::string(EXE) + (a ? " " + std::string(a) : ""); }      // the game explains its options with /h
F(GetCommandLineA) { static uint32_t p = g_str(line()); RET(0, p); } F(GetCommandLineW) { static uint32_t p = g_wstr(line()); RET(0, p); }
uint32_t rt_export(const std::string& name);
uint32_t rt_data(const std::string& name);
extern bool rt_starting;
static std::vector<std::string>& mods() { static std::vector<std::string> v; return v; }
static uint32_t module_(std::string n) {                        // only DLLs this runtime provides can be loaded
    for (char& c : n) c = c == '/' ? '\\' : tolower(c);
    n = n.substr(n.rfind('\\') + 1); if (size_t d = n.rfind('.'); d != std::string::npos) n = n.substr(0, d);
    static const char* have[] = {"kernel32", "msvcr80", "msvcp80", "user32", "dxgi", "d3dx10_42", "d3d10", "pathengine", "fmodex", "fmod_event", "binkw32", "winmm"};
    bool ok = rt_starting;             // the unpacker in fmodex.dll loads what that DLL imports
    for (auto h : have) ok |= n == h;
    rt_log("module %s%s", n.c_str(), ok ? "" : " not available"); if (!ok) return fail(126), 0;
    for (size_t k = 0; k < mods().size(); k++) if (mods()[k] == n) return 0xfc000000 + 0x10000 * k;
    mods().push_back(n); return 0xfc000000 + 0x10000 * (mods().size() - 1);
}
F(GetModuleHandleA) { RET(1, ARG(0) ? module_(cs(ARG(0))) : 0x400000); } F(LoadLibraryA) { RET(1, module_(cs(ARG(0)))); } F(LoadLibraryW) { RET(1, module_(rt_wide(ARG(0)))); } F(FreeLibrary) { RET(1, 1); }
F(GetProcAddress) { uint32_t h = ARG(0), k = (h - 0xfc000000) >> 16; std::string n = ARG(1) < 65536 ? "#" + std::to_string(ARG(1)) : cs(ARG(1)); std::string f = k < mods().size() ? mods()[k] + "!" + n : "?"; uint32_t x = rt_export(f); if (!x) x = rt_data(f); if (!x && rt_starting) RET(2, rt_proc(f)); bool ok = x || rt_has(f); rt_log("GetProcAddress %s%s", f.c_str(), ok ? "" : " not available"); if (!ok) fail(127); RET(2, x ? x : ok ? rt_proc(f) : 0); }
F(GetLastError_) { RET(0, self->last_error); } F(SetLastError_) { self->last_error = ARG(0); RET(1, 0); }
F(GetStartupInfoA) { memset(G(ARG(0)), 0, 68); sto<uint32_t>(ARG(0), 68); RET(1, 0); }
static uint64_t ft() { timespec t; clock_gettime(CLOCK_REALTIME, &t); return (t.tv_sec + 11644473600ull) * 10000000 + t.tv_nsec / 100; }
F(GetSystemTimeAsFileTime) { sto<uint64_t>(ARG(0), ft()); RET(1, 0); }
static void st_(uint32_t p, const tm& t, int ms) { uint16_t v[8] = {(uint16_t)(t.tm_year + 1900), (uint16_t)(t.tm_mon + 1), (uint16_t)t.tm_wday, (uint16_t)t.tm_mday, (uint16_t)t.tm_hour, (uint16_t)t.tm_min, (uint16_t)t.tm_sec, (uint16_t)ms}; memcpy(G(p), v, 16); }
F(GetSystemTime) { time_t t = time(0); tm r; gmtime_r(&t, &r); st_(ARG(0), r, 0); RET(1, 0); } F(GetLocalTime) { time_t t = time(0); tm r; localtime_r(&t, &r); st_(ARG(0), r, 0); RET(1, 0); }
static uint64_t ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
F(GetTickCount) { RET(0, ns() / 1000000); } F(QPC) { sto<uint64_t>(ARG(0), ns() / 100); RET(1, 1); } F(QPF) { sto<uint64_t>(ARG(0), 10000000); RET(1, 1); }
F(GetVersionExA) { uint32_t p = ARG(0); sto<uint32_t>(p + 4, 6); sto<uint32_t>(p + 8, 1); sto<uint32_t>(p + 12, 7601); sto<uint32_t>(p + 16, 2); strcpy(cs(p + 20), "Service Pack 1"); if (ld<uint32_t>(p) >= 156) sto<uint32_t>(p + 148, 1), sto<uint32_t>(p + 152, 0x100); RET(1, 1); }
F(VerSetConditionMask) { s.edx = ARG(1); RET(4, ARG(0)); } F(VerifyVersionInfoA) { RET(4, 1); }
F(GlobalMemoryStatus_) { uint32_t p = ARG(0); sto<uint32_t>(p, 32); sto<uint32_t>(p + 4, 25); for (int k = 2; k < 8; k++) sto<uint32_t>(p + 4 * k, 0x7fff0000); RET(1, 0); }
F(GlobalMemoryStatusEx) { uint32_t p = ARG(0); sto<uint32_t>(p + 4, 25); uint64_t v[7] = {8ull << 30, 6ull << 30, 16ull << 30, 12ull << 30, 0x7ffe0000, 0x70000000, 0}; memcpy(G(p + 8), v, 56); RET(1, 1); }
F(GetProcessAffinityMask) { sto<uint32_t>(ARG(1), 15); sto<uint32_t>(ARG(2), 15); RET(3, 1); }
F(OutputDebugStringA) { rt_log("debug: %s", cs(ARG(0))); RET(1, 0); } void rt_left(int code); F(ExitProcess) { rt_log("ExitProcess(%d) called from %08x", (int)ARG(0), ld<uint32_t>(s.esp)); rt_left((int)ARG(0)); os_exit((int)ARG(0)); }
F(GetProcessHeap) { RET(0, 0xfb000000); } F(HeapAlloc) { uint32_t n = ARG(2), p = g_alloc(n); if (p && ARG(1) & 8) memset(G(p), 0, n); RET(3, p); } F(HeapFree) { g_free(ARG(2)); RET(3, 1); } F(HeapSize) { RET(3, g_size(ARG(2))); } F(LocalAlloc) { uint32_t n = ARG(1), p = g_alloc(n); if (p && ARG(0) & 0x40) memset(G(p), 0, n); RET(2, p); } F(LocalFree) { g_free(ARG(0)); RET(1, 0); }
F(MultiByteToWideChar) { const char* a = cs(ARG(2)); int n = (int)ARG(3); if (n < 0) n = strlen(a) + 1; if (!ARG(5)) RET(6, n); if ((int)ARG(5) < n) { fail(122); RET(6, 0); } for (int k = 0; k < n; k++) sto<uint16_t>(ARG(4) + 2 * k, (uint8_t)a[k]); RET(6, n); }
F(lstrcmpiA_) { RET(2, strcasecmp(cs(ARG(0)), cs(ARG(1)))); } F(lstrlenW_) { uint32_t n = 0; while (ld<uint16_t>(ARG(0) + 2 * n)) n++; RET(1, n); }
F(r0_0) { RET(0, 0); } F(r1_0) { RET(1, 0); } F(r1_1) { RET(1, 1); } F(r2_1) { RET(2, 1); } F(cur) { RET(0, -1); }
#define K "kernel32!"
#define E(n) {K #n, n}
static const Import T[] = {
    E(CreateEventA), E(CreateSemaphoreA), E(CreateMutexA), E(SetEvent), E(ResetEvent), E(ReleaseSemaphore), E(ReleaseMutex), E(CloseHandle), E(WaitForSingleObject), E(WaitForMultipleObjects),
    {K "InitializeCriticalSection", InitCS}, {K "InitializeCriticalSectionAndSpinCount", InitCSS}, {K "EnterCriticalSection", EnterCS}, {K "TryEnterCriticalSection", TryEnterCS}, {K "LeaveCriticalSection", LeaveCS}, {K "DeleteCriticalSection", DeleteCS},
    E(CreateThread), E(ResumeThread), E(GetExitCodeThread), E(GetCurrentThreadId), E(TlsAlloc), E(TlsFree), E(TlsGetValue), E(TlsSetValue), {K "Sleep", Sleep_}, {K "SleepEx", SleepEx_},
    {K "InterlockedIncrement", IInc}, {K "InterlockedDecrement", IDec}, {K "InterlockedExchange", IXchg}, {K "InterlockedExchangeAdd", IAdd}, {K "InterlockedCompareExchange", ICas},
    E(CreateFileA), E(CreateFileW), E(ReadFile), E(WriteFile), E(GetFileSize), E(GetFileAttributesA), E(GetModuleFileNameA), E(GetModuleFileNameW), E(GetCurrentDirectoryA), E(GetCurrentDirectoryW), E(GetCommandLineA), E(GetCommandLineW),
    E(GetModuleHandleA), E(LoadLibraryA), E(LoadLibraryW), E(FreeLibrary), E(GetProcAddress), {K "GetLastError", GetLastError_}, {K "SetLastError", SetLastError_}, E(GetStartupInfoA), E(GetSystemTimeAsFileTime), E(GetSystemTime), E(GetLocalTime), E(GetTickCount),
    {K "QueryPerformanceCounter", QPC}, {K "QueryPerformanceFrequency", QPF}, E(GetVersionExA), E(VerSetConditionMask), E(VerifyVersionInfoA), {K "GlobalMemoryStatus", GlobalMemoryStatus_}, E(GlobalMemoryStatusEx), E(GetProcessAffinityMask), E(OutputDebugStringA), E(ExitProcess),
    E(GetProcessHeap), E(HeapAlloc), E(HeapFree), E(HeapSize), E(LocalAlloc), E(LocalFree), E(MultiByteToWideChar), {K "lstrcmpiA", lstrcmpiA_}, {K "lstrlenW", lstrlenW_},
    {K "SetUnhandledExceptionFilter", r1_0}, {K "IsDebuggerPresent", r0_0}, {K "SetThreadExecutionState", r1_1}, {K "GetCurrentProcess", cur}, {K "SetThreadPriority", r2_1}, {K "SetThreadPriorityBoost", r2_1}, {K "SetThreadAffinityMask", r2_1}, {K "SetThreadIdealProcessor", r2_1},
    {K "GetConsoleWindow", r0_0}, {K "AttachConsole", r1_0}, {K "FreeConsole", r0_0}, {K "GetStdHandle", r1_0},
};
static uint32_t pid = 4242; F(GetCurrentProcessId) { RET(0, pid); }
static const Import T2[] = {E(GetCurrentProcessId)};
IMPORTS(T) IMPORTS(T2)

// ---- less common calls ----
F(ReadFileEx) { read_at = now_ms(); P o = get(ARG(0)); uint32_t ov = ARG(3); if (!o) RET(5, 0); ssize_t n = os_read_at(o->fd, G(ARG(1)), ARG(2), ld<uint32_t>(ov + 8) | (uint64_t)ld<uint32_t>(ov + 12) << 32); if (n < 0) RET(5, 0); sto<uint32_t>(ov, 0); sto<uint32_t>(ov + 4, n); apcs.push_back({ARG(4), 0, (uint32_t)n, ov}); RET(5, 1); }
F(GetFileInformationByHandle) { P o = get(ARG(0)); struct stat st; if (!o || fstat(o->fd, &st)) RET(2, 0); uint32_t p = ARG(1); memset(G(p), 0, 52); uint64_t t = (st.st_mtime + 11644473600ull) * 10000000; sto<uint32_t>(p, 128); for (int k = 0; k < 3; k++) sto<uint64_t>(p + 4 + 8 * k, t); sto<uint32_t>(p + 32, st.st_size >> 32); sto<uint32_t>(p + 36, st.st_size); sto<uint32_t>(p + 40, 1); sto<uint32_t>(p + 48, st.st_ino); RET(2, 1); }
F(GetFileTime) { P o = get(ARG(0)); struct stat st; if (!o || fstat(o->fd, &st)) RET(4, 0); for (int k = 1; k < 4; k++) if (ARG(k)) sto<uint64_t>(ARG(k), (st.st_mtime + 11644473600ull) * 10000000); RET(4, 1); }
F(CreateFileMappingA) { P f = ARG(0) == ~0u ? nullptr : get(ARG(0)); P o = std::make_shared<Obj>(Obj{MAPPING}); struct stat st{}; if (f) { o->fd = dup(f->fd); fstat(o->fd, &st); } o->max = ARG(4) ? ARG(4) : st.st_size; if (!f) { o->start = g_alloc(o->max, 4096); memset(G(o->start), 0, o->max); } RET(6, named(MAPPING, ARG(5), o)); }
F(MapViewOfFile) { P o = get(ARG(0)); if (!o) RET(5, 0); if (o->start) RET(5, o->start + ARG(3)); uint32_t n = ARG(4) ? ARG(4) : o->max - ARG(3), p = g_alloc(n, 4096); if (p && os_read_at(o->fd, G(p), n, ARG(3)) < 0) RET(5, 0); if (p) memset(G(p + n), 0, 1); RET(5, p); }
F(UnmapViewOfFile) { bool anon = false; { std::lock_guard l(m); for (auto& h : handles) anon |= h && h->k == MAPPING && h->start && ARG(0) >= h->start && ARG(0) < h->start + h->max; } if (!anon) g_free(ARG(0)); RET(1, 1); }
struct Find { std::vector<std::pair<std::string, struct stat>> v; size_t at = 0; }; static std::map<uint32_t, Find> finds; static uint32_t find_h = 0x70000;
static bool wild(const char* p, const char* t) { for (; *p; p++, t++) { if (*p == '*') { while (*++p == '*'); if (!*p) return true; for (; *t; t++) if (wild(p, t)) return true; return false; } if (!*t || (*p != '?' && tolower(*p) != tolower(*t))) return false; } return !*t; }
static void found(uint32_t p, const std::pair<std::string, struct stat>& e) { memset(G(p), 0, 320); sto<uint32_t>(p, S_ISDIR(e.second.st_mode) ? 16 : 128); for (int k = 0; k < 3; k++) sto<uint64_t>(p + 4 + 8 * k, (e.second.st_mtime + 11644473600ull) * 10000000); sto<uint32_t>(p + 28, e.second.st_size >> 32); sto<uint32_t>(p + 32, e.second.st_size); snprintf(cs(p + 44), 260, "%s", e.first.c_str()); }
F(FormatMessageW) { std::string m = "system message " + std::to_string(ARG(2)); if (!(ARG(0) & 0x100)) RET(7, 0); sto<uint32_t>(ARG(4), g_wstr(m)); RET(7, m.size()); }
static Find search(const std::string& g) {
    size_t c = g.find_last_of("/\\"); std::string d = c == std::string::npos ? "" : g.substr(0, c), pat = c == std::string::npos ? g : g.substr(c + 1); if (pat == "*.*") pat = "*";
    Find f; std::set<std::string> seen; std::string dirs[2] = {rt_path(d, false), rt_game_path(d)};
    for (auto& h : dirs) if (DIR* x = opendir(h.c_str())) { while (dirent* e = readdir(x)) { struct stat st; if (wild(pat.c_str(), e->d_name) && seen.insert(e->d_name).second && !stat((h + "/" + e->d_name).c_str(), &st)) f.v.push_back({e->d_name, st}); } closedir(x); }
    std::sort(f.v.begin(), f.v.end(), [](auto& a, auto& b) { return strcasecmp(a.first.c_str(), b.first.c_str()) < 0; });
    rt_log("find %s: %zu", g.c_str(), f.v.size()); return f;
}
F(FindFirstFileA) { Find f = search(cs(ARG(0))); if (f.v.empty()) { fail(2); RET(2, -1); } found(ARG(1), f.v[0]); std::lock_guard l(m); finds[find_h += 4] = f; RET(2, find_h); }
F(FindNextFileA) { std::lock_guard l(m); auto i = finds.find(ARG(0)); if (i == finds.end() || ++i->second.at >= i->second.v.size()) { fail(18); RET(2, 0); } found(ARG(1), i->second.v[i->second.at]); RET(2, 1); }
F(FindClose) { std::lock_guard l(m); RET(1, finds.erase(ARG(0)) != 0); }
// the C runtime's version of the same search
static void found_c(uint32_t p, const std::pair<std::string, struct stat>& e) { memset(G(p), 0, 296); if (S_ISDIR(e.second.st_mode)) sto<uint32_t>(p, 16); for (int k = 1; k < 4; k++) sto<int64_t>(p + 8 * k, e.second.st_mtime); sto<uint32_t>(p + 32, e.second.st_size); snprintf(cs(p + 36), 260, "%s", e.first.c_str()); }
F(c_findfirst) { Find f = search(cs(ARG(0))); if (f.v.empty()) CRET(-1); found_c(ARG(1), f.v[0]); std::lock_guard l(m); finds[find_h += 4] = f; CRET(find_h); }
F(c_findnext) { std::lock_guard l(m); auto i = finds.find(ARG(0)); if (i == finds.end() || ++i->second.at >= i->second.v.size()) CRET(-1); found_c(ARG(1), i->second.v[i->second.at]); CRET(0); }
F(c_findclose) { std::lock_guard l(m); CRET(finds.erase(ARG(0)) ? 0 : -1); }
F(GetSystemDirectoryW) { RET(2, puts_(ARG(0), ARG(1), "C:\\Windows\\System32", true)); } F(GetWindowsDirectoryW) { RET(2, puts_(ARG(0), ARG(1), "C:\\Windows", true)); }
static std::string full(std::string v) { return v.size() > 1 && v[1] == ':' ? v : v.empty() || v[0] != '\\' ? std::string(DIR_) + "\\" + v : "C:" + v; }
F(GetFullPathNameA) { std::string v = full(cs(ARG(0))); uint32_t n = puts_(ARG(2), ARG(1), v, false); if (ARG(3)) sto<uint32_t>(ARG(3), ARG(2) + v.rfind('\\') + 1); RET(4, n); } F(GetFullPathNameW) { std::string v = full(rt_wide(ARG(0))); uint32_t n = puts_(ARG(2), ARG(1), v, true); if (ARG(3)) sto<uint32_t>(ARG(3), ARG(2) + 2 * (v.rfind('\\') + 1)); RET(4, n); }
F(FileTimeToSystemTime) { uint64_t v = ld<uint64_t>(ARG(0)); time_t t = v / 10000000 - 11644473600ull; tm r; gmtime_r(&t, &r); st_(ARG(1), r, v / 10000 % 1000); RET(2, 1); }
F(GetTimeZoneInformation) { memset(G(ARG(0)), 0, 172); RET(1, 0); } F(GetProcessTimes) { for (int k = 1; k < 5; k++) sto<uint64_t>(ARG(k), k == 1 ? ft() : clock() * 10ull); RET(5, 1); }
F(GetComputerNameA) { strcpy(cs(ARG(0)), "JC2"); sto<uint32_t>(ARG(1), 3); RET(2, 1); } F(GetEnvironmentStringsW) { static uint32_t p = 0; if (!p) p = g_alloc(16), memset(G(p), 0, 16); RET(0, p); } F(GetStartupInfoW) { memset(G(ARG(0)), 0, 68); sto<uint32_t>(ARG(0), 68); RET(1, 0); }
F(GetModuleHandleExA) { sto<uint32_t>(ARG(2), 0x400000); RET(3, 1); } F(lstrcmpiW) { RET(2, strcasecmp(rt_wide(ARG(0)).c_str(), rt_wide(ARG(1)).c_str())); }
F(RaiseException_) { if (ARG(0) != 0x406d1388) { char b[64]; snprintf(b, 64, "RaiseException %08x", ARG(0)); rt_die(s, b); } RET(4, 0); }      // 406d1388 only names a thread
F(TerminateProcess) { rt_die(s, "TerminateProcess"); } F(UnhandledExceptionFilter_) { rt_die(s, "unhandled exception filter"); }
F(r2_0) { RET(2, 0); } F(r2_m) { RET(2, -1); } F(r3_0) { fail(2); RET(3, 0); } F(r5_1) { RET(5, 1); } F(r7_0) { RET(7, 0); } F(rA_0) { RET(10, 0); } F(r1_m) { RET(1, -1); }
static const Import T3[] = {
    E(ReadFileEx), E(GetFileInformationByHandle), E(GetFileTime), E(CreateFileMappingA), E(MapViewOfFile), E(UnmapViewOfFile), {"msvcr80!_findfirst64i32", c_findfirst}, {"msvcr80!_findnext64i32", c_findnext}, {"msvcr80!_findclose", c_findclose}, E(GetSystemDirectoryW), E(GetWindowsDirectoryW), E(FindFirstFileA), E(FindNextFileA), E(FindClose), E(GetFullPathNameA), E(GetFullPathNameW), E(FileTimeToSystemTime), E(GetTimeZoneInformation), E(GetProcessTimes),
    E(GetComputerNameA), E(GetEnvironmentStringsW), E(GetStartupInfoW), E(GetModuleHandleExA), E(lstrcmpiW), {K "RaiseException", RaiseException_}, E(TerminateProcess), {K "UnhandledExceptionFilter", UnhandledExceptionFilter_},
    {K "CreateToolhelp32Snapshot", r2_m}, {K "Thread32First", r2_0}, {K "Thread32Next", r2_0}, {K "OpenThread", r3_0}, {K "OpenEventA", r3_0}, {K "OpenFileMappingA", r3_0}, {K "SuspendThread", r1_m}, {K "FormatMessageA", r7_0}, E(FormatMessageW), {K "FindResourceW", r3_0}, {K "WriteConsoleA", r5_1}, {K "CreateProcessW", rA_0},
};
IMPORTS(T3)

// ---- what the sound and video libraries need besides ----
F(VirtualAlloc) { if (ARG(0)) RET(4, ARG(0)); uint32_t n = ARG(1), p = g_alloc(n, 4096); if (p) memset(G(p), 0, n); RET(4, p); }
F(VirtualFree) { if (ARG(2) & 0x8000) g_free(ARG(0)); RET(3, 1); }
F(VirtualProtect) { if (ARG(3)) sto<uint32_t>(ARG(3), 0x40); RET(4, 1); }
F(VirtualQuery) { uint32_t a = ARG(0) & ~4095u, v[7] = {a, a, 4, 4096, 0x1000, 4, 0x20000}; memcpy(G(ARG(1)), v, 28); RET(3, 28); }
F(GetSystemInfo) { uint32_t v[9] = {0, 4096, 0x10000, 0x7ffeffff, 15, 4, 586, 0x10000, 0x0f060006}; memcpy(G(ARG(0)), v, 36); RET(1, 0); }
F(SetFilePointer) { P o = get(ARG(0)); if (!o) RET(4, -1); int64_t d = ARG(2) ? (int64_t)((uint64_t)ld<uint32_t>(ARG(2)) << 32 | ARG(1)) : (int32_t)ARG(1); int64_t r = os_seek(o->fd, d, ARG(3)); if (r < 0) { fail(131); RET(4, -1); } if (ARG(2)) sto<uint32_t>(ARG(2), r >> 32); fail(0); RET(4, r); }
F(GetTempPathA) { RET(2, puts_(ARG(1), ARG(0), "C:\\JC2\\Temp\\", false)); } F(GetSystemDirectoryA) { RET(2, puts_(ARG(0), ARG(1), "C:\\Windows\\System32", false)); } F(GetWindowsDirectoryA) { RET(2, puts_(ARG(0), ARG(1), "C:\\Windows", false)); }
F(HeapCreate) { RET(3, 0xfb000000); } F(GetDriveTypeA) { RET(1, 3); } F(OpenFile_) { fail(2); RET(3, -1); } F(DeviceIoControl) { fail(1); RET(8, 0); }
F(CreateWaitableTimerA) { P o = std::make_shared<Obj>(Obj{EVENT}); o->manual = ARG(1); RET(3, named(EVENT, ARG(2), o)); }
F(SetWaitableTimer) {                                         // Obj::max counts the settings, so that a new one ends the last
    P o = get(ARG(0)); if (!o) RET(6, 0); int64_t due = ld<int64_t>(ARG(1)); uint32_t every = ARG(2); int gen;
    if (ARG(3)) rt_die(s, "a waitable timer with a callback");
    { std::lock_guard l(m); o->count = 0; gen = ++o->max; }
    rt_thread([w = std::weak_ptr<Obj>(o), due, every, gen] {
        auto at = std::chrono::steady_clock::now() + std::chrono::nanoseconds((due < 0 ? -due : std::max<int64_t>(due - (int64_t)ft(), 0)) * 100);
        for (;; at += std::chrono::milliseconds(every)) { std::this_thread::sleep_until(at); P o = w.lock(); if (!o) return; { std::lock_guard l(m); if (o->max != gen) return; o->count = 1; changed(*o); } if (!every) return; }
    }); RET(6, 1);
}
static void found_32(uint32_t p, const std::pair<std::string, struct stat>& e) { memset(G(p), 0, 280); if (S_ISDIR(e.second.st_mode)) sto<uint32_t>(p, 16); for (int k = 1; k < 4; k++) sto<uint32_t>(p + 4 * k, e.second.st_mtime); sto<uint32_t>(p + 16, e.second.st_size); snprintf(cs(p + 20), 260, "%s", e.first.c_str()); }
F(findfirst32) { Find f = search(cs(ARG(0))); if (f.v.empty()) CRET(-1); found_32(ARG(1), f.v[0]); std::lock_guard l(m); finds[find_h += 4] = f; CRET(find_h); }
F(findnext32) { std::lock_guard l(m); auto i = finds.find(ARG(0)); if (i == finds.end() || ++i->second.at >= i->second.v.size()) CRET(-1); found_32(ARG(1), i->second.v[i->second.at]); CRET(0); }
static const Import T4[] = {
    E(VirtualAlloc), E(VirtualFree), E(VirtualProtect), E(VirtualQuery), E(GetSystemInfo), E(SetFilePointer), E(GetTempPathA), E(GetSystemDirectoryA), E(GetWindowsDirectoryA), E(HeapCreate), E(GetDriveTypeA), {K "OpenFile", OpenFile_}, E(DeviceIoControl), E(CreateWaitableTimerA), E(SetWaitableTimer),
    {K "DisableThreadLibraryCalls", r1_1}, {K "SetErrorMode", r1_0}, {"msvcr80!_findfirst", findfirst32}, {"msvcr80!_findnext", findnext32},
};
IMPORTS(T4)
