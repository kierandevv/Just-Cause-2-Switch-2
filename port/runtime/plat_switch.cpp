// The Switch 2 side of plat.h and os.h, on libounce and OunceVK.
#ifdef __SWITCH2__
#include "plat.h"
#include "os.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <dirent.h>
#include <errno.h>
#include <malloc.h>
#include <mutex>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <switch.h>
#include <switch2/memory/heap.h>
#define VK_USE_PLATFORM_VI_NN
#include <vulkan/vulkan.h>

// ---- system ----
extern "C" u32 __nx_exception_ignoredebug = 1;
extern "C" { alignas(16) uint8_t __nx_exception_stack[0x10000]; uint64_t __nx_exception_stack_size = sizeof __nx_exception_stack; }
static void crashing(); static void (*on_crash)(const char*, uint64_t); static uint64_t crash_pc, crash_lr;
extern "C" void __libnx_exception_handler(ThreadExceptionDump* x) {
    static std::atomic<bool> twice; if (twice.exchange(true)) for (;;) svcSleepThread(1000000000);      // another thread is writing its report
    crashing();
    fprintf(stderr, "\nCRASH %x at pc %llx, lr %llx, address %llx, sp %llx, base x28 %llx; __libnx_exception_handler is at %p\n", (unsigned)x->error_desc, (unsigned long long)x->pc.x, (unsigned long long)x->lr.x,
        (unsigned long long)x->far.x, (unsigned long long)x->sp.x, (unsigned long long)x->cpu_gprs[28].x, (void*)__libnx_exception_handler);
    u64 fp = x->fp.x; for (int k = 0; k < 24 && fp && !(fp & 7) && fp - x->sp.x < 0x2000000; k++) { fprintf(stderr, " %llx", (unsigned long long)((u64*)fp)[1]); fp = *(u64*)fp; }
    fprintf(stderr, "\n"); fflush(stderr); fsync(fileno(stderr));         // on the card before anything else is tried
    char b[64]; crash_pc = x->pc.x; crash_lr = x->lr.x; snprintf(b, sizeof b, "exception %x", (unsigned)x->error_desc);
    if (on_crash) on_crash(b, x->far.x);
    os_exit(4);
}
static std::atomic<bool> crashed; static void crashing() { crashed = true; }
void os_on_crash(void (*f)(const char*, uint64_t)) { on_crash = f; }
int os_backtrace(void** at, int n) { int k = 0; if (crash_pc && n > 1) at[k++] = (void*)crash_pc, at[k++] = (void*)crash_lr; return k; }
static u64 cores = 7; static int core_n = 3;
static void boost() {                                          // the highest CPU clock the system offers; graphics and memory clocks stay the system's
    u32 r[32]; s32 n = 0; PcvClockRatesListType ty; ClkrstSession c;
    if (R_FAILED(clkrstInitialize())) return;
    if (R_SUCCEEDED(clkrstOpenSession(&c, PcvModuleId_CpuBus, 3))) {
        u32 now = 0, best = 0; clkrstGetClockRate(&c, &now);
        if (R_SUCCEEDED(clkrstGetPossibleClockRates(&c, r, 32, &ty, &n)) && n > 0) best = ty == PcvClockRatesListType_Range ? r[1] : *std::max_element(r, r + n);
        Result e = clkrstSetClockRate(&c, best ? best : 1700000000); u32 then = 0; clkrstGetClockRate(&c, &then); clkrstCloseSession(&c);
        fprintf(stderr, "CPU clock: %u MHz, now %u MHz (%x)\n", now / 1000000, then / 1000000, (unsigned)e);
    }
    clkrstExit();
}
static AppletHookCookie hook; static void on_applet(AppletHookType t, void*) { if (t == AppletHookType_OnOperationMode || t == AppletHookType_OnPerformanceMode) boost(); }
void os_init() {
    appletLockExit();                                          // so that a save in progress can finish
    svcGetInfo(&cores, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0); core_n = __builtin_popcountll(cores);
    u64 heap = 0, used = 0; svcGetInfo(&heap, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0); svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    fprintf(stderr, "Switch 2: core mask %llx, memory %llu MB, used %llu MB\n", (unsigned long long)cores, (unsigned long long)heap >> 20, (unsigned long long)used >> 20);
    os_thread_setup(0); boost(); appletHook(&hook, on_applet, nullptr); appletSetAutoSleepDisabled(false);
}
int os_cores() { return core_n; }
void os_pin() { int c = __builtin_ctzll(cores); svcSetThreadCoreMask(CUR_THREAD_HANDLE, c, 1u << c); }
void os_thread_setup(int priority) {                          // may run on every core. 0x3b is the priority at which the system divides time between threads of equal rank
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, -1, (u32)cores); svcSetThreadPriority(CUR_THREAD_HANDLE, priority > 0 ? 0x2b : 0x3b);
}
void* os_map(uint64_t size) {
    // libounce's malloc takes blocks aligned beyond 64 KB from a small pool, so a large one is aligned by hand
    char* p = (char*)memalign(4096, size + 0x200000); if (p) p = (char*)(((uintptr_t)p + 0x1fffff) & ~(uintptr_t)0x1fffff); else p = (char*)memalign(4096, size);
    fprintf(stderr, "memory for the game: %llu MB at %p; %llu of %llu MB are left\n", (unsigned long long)size >> 20, (void*)p, (unsigned long long)heapGetFreeSize() >> 20, (unsigned long long)heapGetTotalSize() >> 20); if (!p) return nullptr;
    memset(p, 0, size); return p;
}
void* os_zeroed(size_t size) { void* p = memalign(4096, size); if (p) memset(p, 0, size); return p; }
void os_no_access(uint64_t at, size_t size) { svcSetMemoryPermission((void*)at, size, Perm_None); }
// ---- threads ----
// The system's default stack of 128 KB is little for the graphics driver's threads: at least 1 MB for each
extern "C" int __real_pthread_create(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
extern "C" int __wrap_pthread_create(pthread_t* t, const pthread_attr_t* a, void* (*f)(void*), void* p) {
    pthread_attr_t b; void* at = nullptr; size_t n = 0; if (a) b = *a, pthread_attr_getstack(a, &at, &n); else pthread_attr_init(&b);
    if (!at && n < 1 << 20) pthread_attr_setstacksize(&b, 1 << 20);
    return __real_pthread_create(t, &b, f, p);
}
// libounce has no detached threads: one that has ended keeps its stack until it is joined, so the next start joins those before it
static pthread_mutex_t ended_m = PTHREAD_MUTEX_INITIALIZER; static std::vector<pthread_t> ended_threads;
void os_thread(std::function<void()> f, size_t stack) {
    std::vector<pthread_t> old; pthread_mutex_lock(&ended_m); old.swap(ended_threads); pthread_mutex_unlock(&ended_m); for (pthread_t t : old) pthread_join(t, nullptr);
    pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, stack); pthread_t t; auto p = new std::function<void()>(std::move(f));
    int e = pthread_create(&t, &a, [](void* p) -> void* {
        os_thread_setup(0); auto f = (std::function<void()>*)p; (*f)(); delete f;
        pthread_mutex_lock(&ended_m); ended_threads.push_back(pthread_self()); pthread_mutex_unlock(&ended_m); return nullptr; }, p);
    if (e) fprintf(stderr, "pthread_create failed: %d, %llu MB of memory are free\n", e, (unsigned long long)heapGetFreeSize() >> 20);
    pthread_attr_destroy(&a);
}
static std::mutex io[16];                                // file positions are shared, so a read at an offset is two steps under a lock
int64_t os_read_at(int fd, void* to, uint32_t n, uint64_t offset) {
    std::lock_guard<std::mutex> l(io[fd & 15]); int64_t r = -1;
    if (lseek(fd, offset, SEEK_SET) >= 0) for (r = 0; r < n;) { ssize_t k = read(fd, (char*)to + r, n - r); if (k <= 0) { if (k < 0 && !r) r = -1; break; } r += k; }
    return r;
}
int64_t os_seek(int fd, int64_t offset, int from) { return lseek(fd, offset, from); }
bool os_replace(const char* from, const char* to) { if (!rename(from, to)) return true; unlink(to); return !rename(from, to); }
int os_mkdir(const char* path) { return mkdir(path, 0755); }
bool os_wait(void* word, uint32_t old, int64_t ms) { return R_VALUE(svcWaitForAddress(word, 2 /* wait while equal */, (s32)old, ms < 0 ? -1 : ms * 1000000)) != 0xea01; }
void os_wake(void* word, bool all) { svcSignalToAddress(word, 0, 0, all ? -1 : 1); }
void os_yield() { svcSleepThread(-1); }
void os_profile(const char*) {}
static std::string log_file;
void os_log_file(const char* path) { log_file = path; }
static void show_error() {                                     // the end of the log on the screen: without it the system only says that an error occurred
    std::string t; if (FILE* f = fopen(log_file.c_str(), "r")) { fseek(f, 0, SEEK_END); long n = ftell(f), a = n > 1500 ? n - 1500 : 0; fseek(f, a, SEEK_SET); t.resize(n - a); t.resize(fread(&t[0], 1, t.size(), f)); fclose(f); }
    std::string last = t; while (!last.empty() && last.back() == '\n') last.pop_back(); size_t p = last.rfind("STOP:"); if (p == std::string::npos) p = last.rfind('\n'); if (p != std::string::npos) last = last.substr(p); last = last.substr(0, last.find('\n', 1));
    static ErrorApplicationConfig c; if (R_SUCCEEDED(errorApplicationCreate(&c, ("Just Cause 2 had to stop.\n" + last.substr(0, 300) + "\n\nMore is in switch/jc2/jc2.log on the SD card.").c_str(), t.c_str()))) errorApplicationShow(&c);
}
void os_exit(int code) {
    static std::atomic<bool> once; if (once.exchange(true)) for (;;) svcSleepThread(1000000000);
    fflush(0); if (code && !crashed && !log_file.empty()) show_error();
    appletUnlockExit(); if (!crashed) { serviceDispatch(appletGetServiceSession_SelfController(), 0); svcSleepThread(3000000000); }      // tells the system that this is no crash
    svcExitProcess();
}
// libounce and the C library end the program through these; the log says why
static void ended(const char* what, uint64_t code, void* from) {
    static std::atomic<bool> twice; if (!twice.exchange(true)) { fprintf(stderr, "\nSTOP: %s %llx, called from %p; __libnx_exception_handler is at %p\n", what, (unsigned long long)code, from, (void*)__libnx_exception_handler); fflush(stderr); os_exit(5); }
    svcExitProcess();
}
extern "C" void NX_NORETURN diagAbortWithResult(Result r) { if (log_file.empty()) { svcBreak(BreakReason_Panic, (uintptr_t)&r, sizeof r); svcExitProcess(); } ended("libounce error", r, __builtin_return_address(0)); svcExitProcess(); }
extern "C" Result __real_svcBreak(u32, uintptr_t, uintptr_t);
extern "C" Result __wrap_svcBreak(u32 reason, uintptr_t a, uintptr_t b) { if (log_file.empty() || crashed) return __real_svcBreak(reason, a, b); ended("svcBreak", reason, __builtin_return_address(0)); return 0; }
extern "C" void NX_NORETURN __wrap_abort() { ended("abort", 0, __builtin_return_address(0)); svcExitProcess(); }
bool os_compile_hlsl(const char*, size_t, const char*, const char*, std::vector<uint8_t>&, std::vector<uint8_t>&) { return false; }

// ---- screen ----
static NWindow* nw; static std::string error;
const char* plat_error() { return error.c_str(); }
bool plat_docked() { return appletGetOperationMode() == AppletOperationMode_Console; }
bool plat_open(const char*, uint32_t, uint32_t, bool) {
    nw = nwindowGetDefault();
    nwindowSetModeDimensions(nw, 0, 0, 0, 0);                  // each mode's own resolution: 1080p handheld, up to 4K docked
    nwindowSetFrameRates(nw, 60, 60, true);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    return true;
}
void plat_size(uint32_t& w, uint32_t& h) { u32 a = 1920, b = 1080; nwindowGetDimensions(nw, &a, &b); w = a; h = b; }
void plat_resize(uint32_t, uint32_t) {}
void* win_handle() { return nw; }
extern "C" PFN_vkVoidFunction vkGetInstanceProcAddr(VkInstance, const char*);
void* plat_vk_loader() { return (void*)vkGetInstanceProcAddr; }
std::vector<const char*> plat_vk_extensions() { return {"VK_KHR_surface", "VK_NN_vi_surface"}; }
bool plat_vk_surface(void* inst, void* out) {
    auto make = (PFN_vkCreateViSurfaceNN)vkGetInstanceProcAddr((VkInstance)inst, "vkCreateViSurfaceNN");
    VkViSurfaceCreateInfoNN i{VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN}; i.window = nw;
    VkResult r = make ? make((VkInstance)inst, &i, nullptr, (VkSurfaceKHR*)out) : VK_ERROR_EXTENSION_NOT_PRESENT;
    if (r) error = "vkCreateViSurfaceNN: " + std::to_string(r);
    return !r;
}

// ---- controllers: Joy-Con pair, handheld or Pro Controller. Buttons go by position, as the game's Xbox layout has them ----
static PadState ps; static HidVibrationDeviceHandle vib[3][2]; static uint32_t vib_ok;
uint64_t plat_ms() { return armTicksToNs(armGetSystemTick()) / 1000000; }
uint8_t plat_key(const char*) { return 0; }
std::string plat_key_name(uint8_t) { return ""; }
static bool swap_ab() { static int v = -1; if (v < 0) { const char* e = getenv("JC2_SWAP_AB"); v = e && atoi(e); } return v; }
void rt_quit(); void rt_docked(bool on);
void plat_pump() {
    static bool first = true; static u64 last; static uint64_t flushed;
    if (first) { first = false; padInitializeDefault(&ps); const u32 id[3] = {HidNpadIdType_No1, HidNpadIdType_No1, HidNpadIdType_Handheld}, st[3] = {HidNpadStyleTag_NpadFullKey, HidNpadStyleTag_NpadJoyDual, HidNpadStyleTag_NpadHandheld};
        for (int k = 0; k < 3; k++) if (R_SUCCEEDED(hidInitializeVibrationDevices(vib[k], 2, (HidNpadIdType)id[k], (HidNpadStyleTag)st[k]))) vib_ok |= 1 << k; }
    uint64_t t = plat_ms(); if (t - flushed > 2000) flushed = t, fflush(stderr);
    static uint64_t told; if (t - told > 10000) told = t, fprintf(stderr, "memory: %llu MB free\n", (unsigned long long)heapGetFreeSize() >> 20);
    u64 tick = armGetSystemTick(); if (armTicksToNs(tick - last) < 2000000) return; last = tick;     // the game asks far more often than anything changes
    if (!appletMainLoop()) rt_quit();
    static int dock = -1; int now = plat_docked(); if (dock >= 0 && now != dock) rt_docked(now); dock = now;
    padUpdate(&ps); u64 b = padGetButtons(&ps); static Pad was; static bool there; Pad p{};
    const u64 south = swap_ab() ? HidNpadButton_A : HidNpadButton_B, east = swap_ab() ? HidNpadButton_B : HidNpadButton_A, west = swap_ab() ? HidNpadButton_X : HidNpadButton_Y, north = swap_ab() ? HidNpadButton_Y : HidNpadButton_X;
    const struct { u64 from; uint16_t to; } M[] = {{HidNpadButton_Up, 1}, {HidNpadButton_Down, 2}, {HidNpadButton_Left, 4}, {HidNpadButton_Right, 8}, {HidNpadButton_Plus, 16}, {HidNpadButton_Minus, 32}, {HidNpadButton_StickL, 64},
        {HidNpadButton_StickR, 128}, {HidNpadButton_L, 256}, {HidNpadButton_R, 512}, {south, 0x1000}, {east, 0x2000}, {west, 0x4000}, {north, 0x8000}};
    for (auto& x : M) if (b & x.from) p.buttons |= x.to;
    p.lt = b & HidNpadButton_ZL ? 255 : 0; p.rt = b & HidNpadButton_ZR ? 255 : 0;
    HidAnalogStickState l = padGetStickPos(&ps, 0), r = padGetStickPos(&ps, 1); auto c = [](s32 v) { return (int16_t)std::clamp(v, -32767, 32767); };
    p.lx = c(l.x); p.ly = c(l.y); p.rx = c(r.x); p.ry = c(r.y);
    bool on = padIsConnected(&ps); if (on != there || memcmp(&p, &was, sizeof p)) win_pad(was = p, there = on);
}
void plat_rumble(uint16_t low, uint16_t high) {
    HidVibrationValue v{low / 65535.f, 160, high / 65535.f, 320}, two[2] = {v, v}; u32 st = padGetStyleSet(&ps);
    int k = padIsHandheld(&ps) ? 2 : st & HidNpadStyleTag_NpadFullKey ? 0 : 1; if (vib_ok >> k & 1) hidSendVibrationValues(vib[k], two, 2);
}

void rt_mark(const char*, uint32_t);
// ---- sound: every stream is converted to 48 kHz stereo when it is put, and mixed by one thread ----
struct Sound {
    static const uint32_t N = 1 << 16; int16_t ring[N][2]; std::atomic<uint64_t> w{0}, r{0};       // sample pairs
    uint32_t rate, chans, bits, frame; bool flt; std::atomic<bool> paused{false}; std::atomic<float> gain{1}; double at = 0; float last[2]{};
};
static pthread_mutex_t snd_m = PTHREAD_MUTEX_INITIALIZER; static std::vector<Sound*> sounds;
static void mixer() {
    os_thread_setup(1); static const int FR = 512, NB = 4; static AudioOutBuffer b[NB]; int16_t* mem = (int16_t*)memalign(4096, 4096 * NB);
    if (!mem || R_FAILED(audoutInitialize()) || R_FAILED(audoutStartAudioOut())) { fprintf(stderr, "no sound output\n"); return; }
    fprintf(stderr, "sound output: %u Hz, %u channels\n", audoutGetSampleRate(), audoutGetChannelCount());
    auto fill = [&](AudioOutBuffer* o) {
        int16_t* d = (int16_t*)o->buffer; static int32_t mix[FR][2]; memset(mix, 0, sizeof mix);
        pthread_mutex_lock(&snd_m);
        for (Sound* s : sounds) if (!s->paused) { uint64_t r = s->r, n = std::min<uint64_t>(FR, s->w.load(std::memory_order_acquire) - r); float g = s->gain;
            for (uint64_t k = 0; k < n; k++) for (int c = 0; c < 2; c++) mix[k][c] += (int32_t)(s->ring[(r + k) % Sound::N][c] * g); s->r.store(r + n, std::memory_order_release); }
        pthread_mutex_unlock(&snd_m);
        for (int k = 0; k < FR; k++) for (int c = 0; c < 2; c++) d[2 * k + c] = (int16_t)std::clamp(mix[k][c], -32768, 32767);
        armDCacheFlush(d, 4 * FR); rt_mark("handing over sound", 0); audoutAppendAudioOutBuffer(o); rt_mark("handed over sound", 0);
    };
    for (int k = 0; k < NB; k++) { b[k] = {}; b[k].buffer = (u8*)mem + 4096 * k; b[k].buffer_size = 4096; b[k].data_size = 4 * FR; fill(&b[k]); }
    for (;;) { AudioOutBuffer* done = nullptr; u32 n = 0; if (R_SUCCEEDED(audoutWaitPlayFinish(&done, &n, 100000000)) && n) while (done) { fill(done); done = nullptr; n = 0; if (R_FAILED(audoutGetReleasedAudioOutBuffer(&done, &n)) || !n) break; } }
}
Sound* snd_open(uint32_t rate, uint32_t chans, uint32_t bits, bool flt, bool) {
    static bool started; Sound* s = new Sound; s->rate = rate; s->chans = chans; s->bits = bits; s->flt = flt; s->frame = chans * bits / 8;
    pthread_mutex_lock(&snd_m); sounds.push_back(s); pthread_mutex_unlock(&snd_m);
    if (!started) started = true, os_thread(mixer, 0x20000);
    return s;
}
void snd_put(Sound* s, const void* data, uint32_t bytes) {
    const uint8_t* d = (const uint8_t*)data; uint64_t w = s->w; const double step = s->rate / 48000.0;
    auto one = [&](const uint8_t* p) { switch (s->bits) { case 8: return (p[0] - 128) * 256.f; case 16: { int16_t v; memcpy(&v, p, 2); return (float)v; } default: if (s->flt) { float v; memcpy(&v, p, 4); return v * 32767.f; } int32_t v; memcpy(&v, p, 4); return v / 65536.f; } };
    for (uint32_t k = 0; k + s->frame <= bytes; k += s->frame) {
        float now[2] = {one(d + k), s->chans > 1 ? one(d + k + s->bits / 8) : 0}; if (s->chans == 1) now[1] = now[0];
        for (; s->at < 1; s->at += step) { if (w - s->r.load(std::memory_order_acquire) >= Sound::N) break; for (int c = 0; c < 2; c++) s->ring[w % Sound::N][c] = (int16_t)std::clamp(s->rate == 48000 ? now[c] : s->last[c] + (now[c] - s->last[c]) * (float)s->at, -32768.f, 32767.f); w++; }
        s->at = s->at < 1 ? 0 : s->at - 1; s->last[0] = now[0]; s->last[1] = now[1];
    }
    s->w.store(w, std::memory_order_release);
}
uint64_t snd_queued(Sound* s) { return (s->w - s->r) * s->rate / 48000 * s->frame; }
void snd_clear(Sound* s) { pthread_mutex_lock(&snd_m); s->r = s->w.load(); pthread_mutex_unlock(&snd_m); }
void snd_pause(Sound* s, bool on) { s->paused = on; }
void snd_gain(Sound* s, float v) { s->gain = v; }
void snd_close(Sound* s) { pthread_mutex_lock(&snd_m); std::erase(sounds, s); pthread_mutex_unlock(&snd_m); delete s; }
#endif
