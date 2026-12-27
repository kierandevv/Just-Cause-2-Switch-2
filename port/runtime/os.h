// The few things the runtime needs from the host system beyond standard C++ and basic POSIX file calls.
#pragma once
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <functional>
#include <vector>
#ifndef O_BINARY
#define O_BINARY 0
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
void os_init();                                             // once, first thing in main
bool os_map_at(uint64_t at, uint64_t size);                 // zeroed memory at a fixed address (x86)
void* os_map(uint64_t size);                                // zeroed memory anywhere (ARM)
void* os_zeroed(size_t size);                               // zeroed memory, cheap until touched
void os_no_access(uint64_t at, size_t size);
void os_on_crash(void (*f)(const char* what, uint64_t address));
int64_t os_read_at(int fd, void* to, uint32_t n, uint64_t offset);
int64_t os_seek(int fd, int64_t offset, int from);          // 64-bit lseek
bool os_replace(const char* from, const char* to);          // rename that overwrites
int os_backtrace(void** at, int n);                         // return addresses of the calling thread, also from a crash handler
int os_mkdir(const char* path);
bool os_wait(void* word, uint32_t old, int64_t ms);         // sleeps while the 32-bit word is `old`, ms < 0: no limit; false: time is up. May wake up early.
void os_wake(void* word, bool all);

// For tests: JC2_SHAKE=n disturbs the timing on purpose, so that what depends on luck goes wrong soon. Threads yield or stop for a moment at locks,
// waits and hand-overs, on Windows also anywhere else. n: how often, 1 a little, 10 much. Set by the program, never before its start.
extern int os_shaking;
void os_shake_now();
inline void os_shake() { if (os_shaking) [[unlikely]] os_shake_now(); }
void os_shake_start(int much);
// Where each other thread is: its place in the program and what its stack holds. False where the system does not tell (all but Windows)
bool os_threads(const std::function<void(uint32_t id, uint64_t at, const uint64_t* stack, size_t n)>& f);

// A small lock: free 0, taken 1, taken with sleepers 2
inline void os_pause() {
#ifdef __x86_64__
    __builtin_ia32_pause();
#else
    __asm__ volatile("yield");
#endif
}
inline bool os_trylock(uint32_t* w) { uint32_t e = 0; return __atomic_compare_exchange_n(w, &e, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED); }
inline void os_lock(uint32_t* w) {
    os_shake();
    if (os_trylock(w)) return;
    for (int k = 0; k < 60; k++) { os_pause(); if (!__atomic_load_n(w, __ATOMIC_RELAXED) && os_trylock(w)) return; }
    while (__atomic_exchange_n(w, 2u, __ATOMIC_ACQUIRE)) os_wait(w, 2, -1);
}
inline void os_unlock(uint32_t* w) { os_shake(); if (__atomic_exchange_n(w, 0u, __ATOMIC_SEQ_CST) == 2) os_wake(w, false); }
struct HostLock { uint32_t w = 0; void lock() { os_lock(&w); } void unlock() { os_unlock(&w); } bool try_lock() { return os_trylock(&w); } };
int os_cores();
void os_yield();
void os_thread(std::function<void()> f, size_t stack);      // a detached thread; code that touches guest memory uses rt_thread of rt.h
void os_thread_setup(int priority);                         // called by each thread for itself; 1: above the others
void os_pin();                                              // the calling thread stays on the first core
void os_log_file(const char* path);                         // Switch 2: what os_exit shows when the code is not 0
void os_profile(const char* path);                          // samples all threads about every millisecond into a file (Windows; tools/prof.py reads it)
[[noreturn]] void os_exit(int code);                        // at once, without waiting for other threads or drivers
// HLSL to DXBC with the system's compiler; false where there is none
bool os_compile_hlsl(const char* source, size_t n, const char* entry, const char* profile, std::vector<uint8_t>& out, std::vector<uint8_t>& messages);
