#include "os.h"
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <atomic>
#include <chrono>
#include <thread>
// ---- timing disturbed on purpose, for tests ----
int os_shaking;
static uint32_t dice() { static std::atomic<uint32_t> seeds{1}; static thread_local uint32_t x; if (!x) x = seeds++ * 2654435761u ^ (uint32_t)std::chrono::steady_clock::now().time_since_epoch().count() | 1; x ^= x << 13; x ^= x >> 17; return x ^= x << 5; }
void os_shake_now() {
    uint32_t r = dice() % 100000, n = os_shaking;
    if (r < n * 5) std::this_thread::sleep_for(std::chrono::microseconds(500 + dice() % 4000));
    else if (r < n * 100) { auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(dice() % 60); while (std::chrono::steady_clock::now() < end) os_pause(); }
    else if (r < n * 1000) os_yield();
}
#ifndef _WIN32
bool os_threads(const std::function<void(uint32_t, uint64_t, const uint64_t*, size_t)>&) { return false; }
void os_shake_start(int much) { os_shaking = much; }
#endif
#ifndef __SWITCH2__                                         // see plat_switch.cpp
void os_thread(std::function<void()> f, size_t stack) {
    pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, stack); pthread_t t; auto p = new std::function<void()>(std::move(f));
    int e = pthread_create(&t, &a, [](void* p) -> void* { os_thread_setup(0); auto f = (std::function<void()>*)p; (*f)(); delete f; return nullptr; }, p);
    if (e) fprintf(stderr, "pthread_create failed: %d\n", e); else pthread_detach(t);
    pthread_attr_destroy(&a);
}
#endif
#ifdef __SWITCH2__                                          // see plat_switch.cpp
#elif defined(_WIN32)
#include <io.h>
#include <direct.h>
#include <locale.h>
#include <windows.h>
#include <string>
#include <mmsystem.h>
#include <algorithm>
static void (*on_crash)(const char*, uint64_t);
void os_init() {
    setlocale(LC_CTYPE, ".UTF8");                           // file names are UTF-8 everywhere in the runtime
    timeBeginPeriod(1);                                     // 1 ms sleeps instead of 15 ms
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
}
// Windows places heaps, stacks and DLLs at random, now and then inside the range we need. Then run the program again as a
// child whose range is reserved before anything in it has started.
static void again(void* at, uint64_t size) {
    static wchar_t exe[1024]; GetModuleFileNameW(0, exe, 1024);
    HANDLE job = CreateJobObjectW(0, 0); JOBOBJECT_EXTENDED_LIMIT_INFORMATION k{}; k.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &k, sizeof k);   // the child ends with us
    for (int n = 0; n < 50; n++) {
        STARTUPINFOW si; GetStartupInfoW(&si); PROCESS_INFORMATION pi;
        if (!CreateProcessW(exe, GetCommandLineW(), 0, 0, TRUE, CREATE_SUSPENDED, 0, 0, &si, &pi)) return;
        if (!VirtualAllocEx(pi.hProcess, at, size, MEM_RESERVE, PAGE_READWRITE)) { TerminateProcess(pi.hProcess, 1); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); continue; }
        AssignProcessToJobObject(job, pi.hProcess); ResumeThread(pi.hThread); WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code); ExitProcess(code);
    }
}
bool os_map_at(uint64_t at, uint64_t size) {
    void* p = (void*)at; MEMORY_BASIC_INFORMATION i;
    if (VirtualAlloc(p, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) == p) return true;
    if (VirtualQuery(p, &i, sizeof i) && i.State == MEM_RESERVE && i.AllocationBase == p && i.RegionSize == size) return VirtualAlloc(p, size, MEM_COMMIT, PAGE_READWRITE) == p;
    again(p, size); return false;
}
void* os_zeroed(size_t size) { return VirtualAlloc(0, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); }
void os_no_access(uint64_t at, size_t size) { DWORD old; VirtualProtect((void*)at, size, PAGE_NOACCESS, &old); }
static LONG WINAPI filter(EXCEPTION_POINTERS* e) {
    auto r = e->ExceptionRecord; char b[48]; bool mem = r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters > 1;
    if (mem) snprintf(b, sizeof b, r->ExceptionInformation[0] ? "bad write" : "bad read"); else snprintf(b, sizeof b, "exception %08lx", r->ExceptionCode);
    on_crash(b, mem ? r->ExceptionInformation[1] : (uint64_t)r->ExceptionAddress); return EXCEPTION_EXECUTE_HANDLER;
}
void os_on_crash(void (*f)(const char*, uint64_t)) { on_crash = f; SetUnhandledExceptionFilter(filter); }
int64_t os_read_at(int fd, void* to, uint32_t n, uint64_t offset) {
    OVERLAPPED o{}; o.Offset = (DWORD)offset; o.OffsetHigh = offset >> 32; DWORD got = 0;
    if (ReadFile((HANDLE)_get_osfhandle(fd), to, n, &got, &o)) return got;
    return GetLastError() == ERROR_HANDLE_EOF ? 0 : -1;
}
int os_backtrace(void** at, int n) { return CaptureStackBackTrace(1, n, at, nullptr); }
int64_t os_seek(int fd, int64_t offset, int from) { return _lseeki64(fd, offset, from); }
static bool wide(const char* s, wchar_t (&w)[1024]) { return MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 1024) > 0; }
bool os_replace(const char* from, const char* to) { wchar_t a[1024], b[1024]; return wide(from, a) && wide(to, b) && MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING); }
int os_mkdir(const char* path) { return _mkdir(path); }
bool os_wait(void* word, uint32_t old, int64_t ms) { return WaitOnAddress(word, &old, 4, ms < 0 ? INFINITE : (DWORD)ms) || GetLastError() != ERROR_TIMEOUT; }
void os_wake(void* word, bool all) { if (all) WakeByAddressAll(word); else WakeByAddressSingle(word); }
#include <tlhelp32.h>
static const char* prof_path;
static DWORD WINAPI prof(void*) {
    FILE* f = fopen(prof_path, "wb"); if (!f) return 0; uint64_t base = (uint64_t)GetModuleHandleW(0); fwrite(&base, 8, 1, f); SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    struct T { DWORD id; HANDLE h; uint64_t cpu; }; std::vector<T> ts; DWORD me = GetCurrentThreadId();
    for (uint32_t n = 0;; n++) {
        if (n % 1000 == 0) {
            if (FILE* m = fopen((std::string(prof_path) + ".txt").c_str(), "w")) { HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0); MODULEENTRY32 e{}; e.dwSize = sizeof e; for (BOOL ok = Module32First(s, &e); ok; ok = Module32Next(s, &e)) fprintf(m, "%llx %lx %s\n", (unsigned long long)e.modBaseAddr, e.modBaseSize, e.szModule); CloseHandle(s); fclose(m); }
            for (auto& t : ts) CloseHandle(t.h); ts.clear(); HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); THREADENTRY32 e{}; e.dwSize = sizeof e;
            for (BOOL ok = Thread32First(s, &e); ok; ok = Thread32Next(s, &e)) if (e.th32OwnerProcessID == GetCurrentProcessId() && e.th32ThreadID != me) if (HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, 0, e.th32ThreadID)) ts.push_back({e.th32ThreadID, h, 0});
            CloseHandle(s); fflush(f);
        }
        for (auto& t : ts) {                                // only threads that have run since the last sample
            ULONG64 c = 0; QueryThreadCycleTime(t.h, &c); if (c - t.cpu < 200000) { t.cpu = c; continue; }
            CONTEXT x; x.ContextFlags = CONTEXT_CONTROL; if (SuspendThread(t.h) == ~0u) continue; BOOL ok = GetThreadContext(t.h, &x); ResumeThread(t.h); QueryThreadCycleTime(t.h, &t.cpu);
            if (ok) { uint64_t r[3] = {(uint64_t)GetTickCount64() << 32 | t.id, x.Rip, x.Rsp}; fwrite(r, 8, 3, f); }
        }
        Sleep(1);
    }
}
static std::vector<std::pair<uint32_t, HANDLE>> all_threads() {         // but the calling one
    std::vector<std::pair<uint32_t, HANDLE>> r; HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); THREADENTRY32 e{}; e.dwSize = sizeof e;
    for (BOOL ok = Thread32First(s, &e); ok; ok = Thread32Next(s, &e)) if (e.th32OwnerProcessID == GetCurrentProcessId() && e.th32ThreadID != GetCurrentThreadId())
        if (HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, 0, e.th32ThreadID)) r.push_back({e.th32ThreadID, h});
    CloseHandle(s); return r;
}
bool os_threads(const std::function<void(uint32_t, uint64_t, const uint64_t*, size_t)>& f) {
    static uint64_t stack[4096];                            // nothing may be allocated while a thread is stopped: it may hold the heap's lock
    for (auto& [id, h] : all_threads()) {
        CONTEXT x; x.ContextFlags = CONTEXT_CONTROL; size_t n = 0; BOOL ok = SuspendThread(h) != ~0u; if (!ok) { CloseHandle(h); continue; }
        ok = GetThreadContext(h, &x); if (ok) { SIZE_T got = 0; MEMORY_BASIC_INFORMATION i; if (VirtualQuery((void*)x.Rsp, &i, sizeof i)) got = std::min<uint64_t>(sizeof stack, (uint64_t)i.BaseAddress + i.RegionSize - x.Rsp); memcpy(stack, (void*)x.Rsp, got); n = got / 8; }
        ResumeThread(h); CloseHandle(h); if (ok) f(id, x.Rip, stack, n);
    }
    return true;
}
static DWORD WINAPI shaker(void*) {                         // stops one thread after another for a moment, wherever it is
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL); std::vector<std::pair<uint32_t, HANDLE>> ts; auto listed = GetTickCount64() - 5000;
    for (;;) {
        if (GetTickCount64() - listed > 3000) { for (auto& t : ts) CloseHandle(t.second); ts = all_threads(); listed = GetTickCount64(); }
        if (!ts.empty()) { HANDLE h = ts[dice() % ts.size()].second; if (SuspendThread(h) != ~0u) { uint32_t r = dice() % 200; if (r > 100) Sleep(r == 101 ? 40 : r < 110 ? 5 : 1); else for (uint32_t k = dice() % 4000; k; k--) os_pause(); ResumeThread(h); } }
        Sleep(std::max(1, 20 / os_shaking));
    }
}
void os_shake_start(int much) { os_shaking = much; if (much > 0) CloseHandle(CreateThread(0, 0, shaker, 0, 0, 0)); }
void os_profile(const char* path) { prof_path = path; CloseHandle(CreateThread(0, 0, prof, 0, 0, 0)); }
void* os_map(uint64_t) { return nullptr; }
int os_cores() { return 4; }
void os_yield() { SwitchToThread(); }
void os_thread_setup(int) {}
void os_pin() {}
void os_exit(int code) { fflush(0); TerminateProcess(GetCurrentProcess(), code); for (;;) Sleep(1000); }
struct Blob { virtual HRESULT WINAPI qi(REFIID, void**) = 0; virtual ULONG WINAPI addref() = 0; virtual ULONG WINAPI release() = 0; virtual void* WINAPI data() = 0; virtual SIZE_T WINAPI size() = 0; };
bool os_compile_hlsl(const char* source, size_t n, const char* entry, const char* profile, std::vector<uint8_t>& out, std::vector<uint8_t>& messages) {
    typedef HRESULT(WINAPI * Fn)(const void*, SIZE_T, const char*, const void*, void*, const char*, const char*, UINT, UINT, Blob**, Blob**);
    static Fn f = [] { HMODULE m = LoadLibraryExW(L"d3dcompiler_47.dll", 0, LOAD_LIBRARY_SEARCH_SYSTEM32); return m ? (Fn)(void*)GetProcAddress(m, "D3DCompile") : nullptr; }();
    if (!f) return false;
    Blob *code = nullptr, *text = nullptr; HRESULT r = f(source, n, 0, 0, 0, entry, profile, 0, 0, &code, &text);
    auto take = [](Blob* b, std::vector<uint8_t>& v) { if (b) { v.assign((uint8_t*)b->data(), (uint8_t*)b->data() + b->size()); b->release(); } };
    take(code, out); take(text, messages); return r >= 0;
}
#else
#include <errno.h>
#include <initializer_list>
#include <linux/futex.h>
#include <sched.h>
#include <sys/syscall.h>
#include <time.h>
#include <signal.h>
#include <execinfo.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
static void (*on_crash)(const char*, uint64_t);
void os_init() {}
bool os_map_at(uint64_t at, uint64_t size) { return mmap((void*)at, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0) == (void*)at; }
void* os_map(uint64_t size) { void* p = mmap(0, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); return p == MAP_FAILED ? nullptr : p; }
int os_cores() { return 4; }
void os_yield() { sched_yield(); }
void os_thread_setup(int) {}
void os_pin() {}
void* os_zeroed(size_t size) { return mmap(0, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); }
void os_no_access(uint64_t at, size_t size) { mprotect((void*)at, size, PROT_NONE); }
static void handler(int sig, siginfo_t* i, void*) { on_crash(strsignal(sig), (uint64_t)i->si_addr); }
void os_on_crash(void (*f)(const char*, uint64_t)) {
    on_crash = f; stack_t ss{}; ss.ss_sp = malloc(1 << 16); ss.ss_size = 1 << 16; sigaltstack(&ss, 0);
    struct sigaction sa{}; sa.sa_sigaction = handler; sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (int g : {SIGSEGV, SIGBUS, SIGFPE, SIGILL}) sigaction(g, &sa, 0);
}
int64_t os_read_at(int fd, void* to, uint32_t n, uint64_t offset) { return pread(fd, to, n, offset); }
int os_backtrace(void** at, int n) { return backtrace(at, n); }
int64_t os_seek(int fd, int64_t offset, int from) { return lseek(fd, offset, from); }
bool os_replace(const char* from, const char* to) { return !rename(from, to); }
int os_mkdir(const char* path) { return mkdir(path, 0755); }
bool os_wait(void* word, uint32_t old, int64_t ms) { timespec t{ms / 1000, ms % 1000 * 1000000}; return !syscall(SYS_futex, word, FUTEX_WAIT_PRIVATE, old, ms < 0 ? nullptr : &t, 0, 0) || errno != ETIMEDOUT; }
void os_wake(void* word, bool all) { syscall(SYS_futex, word, FUTEX_WAKE_PRIVATE, all ? 1 << 30 : 1, 0, 0, 0); }
void os_profile(const char*) {}
void os_exit(int code) { fflush(0); _exit(code); }
bool os_compile_hlsl(const char*, size_t, const char*, const char*, std::vector<uint8_t>&, std::vector<uint8_t>&) { return false; }
#endif
