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
#include <math.h>
#include <mutex>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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

static PadState ps;
uint64_t plat_ms() { return armTicksToNs(armGetSystemTick()) / 1000000; }
// ---- turning the camera: motion sensor and Joy-Con 2 mouse ----
// Settings are read at the first use, because main() sets them from jc2.ini
static float number(const char* name, float d) { const char* e = getenv(name); char* end; float v = e ? strtof(e, &end) : d; return e && (end == e || !isfinite(v)) ? d : v; }
static int choice(const char* name, std::initializer_list<const char*> words) {          // index of the word; the first is the default
    const char* e = getenv(name); int k = 0; if (!e || !*e) return 0; for (const char* w : words) { if (!strcasecmp(e, w)) return k; k++; }
    fprintf(stderr, "jc2.ini: %s = %s is unknown, using %s\n", name, e, *words.begin()); return 0;
}
struct Setup {
    int position = choice("JC2_BUTTONS", {"labels", "position"}), gyro = choice("JC2_GYRO", {"always", "aim", "off"}), mouse = choice("JC2_MOUSE", {"on", "loose", "off"}), hand = choice("JC2_MOUSE_HAND", {"either", "left", "right"});
    float gx = number("JC2_GYRO_YAW", 1.5f), gy = number("JC2_GYRO_PITCH", 1.5f), mx = number("JC2_MOUSE_YAW", .06f), my = number("JC2_MOUSE_PITCH", .06f);
};
static const Setup& setup() { static const Setup s; return s; }
void rt_mark(const char*, uint32_t = 0);
static uint64_t first_ms() { static const uint64_t t = plat_ms(); return t; }
static void say(const char* f, ...) {                           // for the log: what happens to the input, at most 80 lines
    static int left = 100; const uint64_t first = first_ms(); if (left <= 0) return; left--; va_list a; va_start(a, f); char b[1200]; vsnprintf(b, sizeof b, f, a); va_end(a); fprintf(stderr, "input: %s\n", b); if (plat_ms() - first < 20000) fflush(stderr), fsync(fileno(stderr));      // while it starts each line is on the card at once
}
// For finding what ends a start: the first times each step is told before it is taken
static int early = 3; static void step(const char* what) { rt_mark(what); if (early > 0) say("next: %s", what); }
struct V3 { float x, y, z; };
static V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
static float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static float len(V3 a) { return sqrtf(dot(a, a)); }
static V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static V3 least(V3 a, V3 b) { return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)}; }
static V3 most(V3 a, V3 b) { return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}; }

// The six-axis sensor as hid reports it: x to the right, y away from the player over the shoulder buttons, z out of the front; angular velocity in turns
// per second, right-handed; acceleration in g and pointing down, (0, 0, -1) for a controller that lies on its back. 200 samples a second, the last 16 are kept.
struct Sensor {
    const char* name; HidNpadIdType id; HidNpadStyleTag style; int index;
    HidSixAxisSensorHandle h; bool ok; uint64_t last, read, heard, tried; bool primed, turning; float step;      // step: usual seconds between samples
    V3 up, bias, cand, sum, wlo, whi, alo, ahi; bool has_cand; float still; int n;                                // up: against gravity, seen from the controller
    float yaw, pitch, ratio_ours, ratio_theirs; bool told; HidDirectionState dir;
    bool live(uint64_t t) const { return heard && t - heard < 300; }
    // What the sensor shows at rest is taken off: two windows of a second in a row that hardly vary and agree (the way of nxnative, see THIRD-PARTY.md)
    void rest(V3 w, V3 a, float dt) {
        if (!n) wlo = whi = w, alo = ahi = a, sum = {}, still = 0;
        wlo = least(wlo, w); whi = most(whi, w); alo = least(alo, a); ahi = most(ahi, a); sum = sum + w; n++; still += dt;
        const float W = 1.5f / 360, A = .04f; V3 d = whi - wlo, e = ahi - alo;
        if (std::max({d.x, d.y, d.z}) > W || std::max({e.x, e.y, e.z}) > A) { n = 0; has_cand = false; return; }
        if (still < 1) return;
        V3 m = sum * (1.f / n); n = 0; if (len(m) > 3.f / 360) { has_cand = false; return; }
        if (len(m - bias) < .3f / 360) bias = bias + (m - bias) * .3f, has_cand = false; else if (has_cand && len(m - cand) < .3f / 360) bias = m, has_cand = false; else cand = m, has_cand = true;
    }
    void sample(const HidSixAxisSensorState& s, float dt, bool follows) {
        V3 w{s.angular_velocity.x, s.angular_velocity.y, s.angular_velocity.z}, a{s.acceleration.x, s.acceleration.y, s.acceleration.z}; float g = len(a); if (!isfinite(len(w)) || !isfinite(g) || len(w) > 20) return;
        if (!primed) { if (g < .5f || g > 1.5f) return; up = a * (-1 / g); primed = true; }
        rest(w, a, dt); w = w - bias;
        if (float r = len(w) * dt * 6.2831853f; r > 1e-7f) { V3 k = w * (-1 / len(w)); up = up * cosf(r) + cross(k, up) * sinf(r) + k * (dot(k, up) * (1 - cosf(r))); }      // the world turns the other way
        if (g > .9f && g < 1.1f) up = up + (a * (-1 / g) - up) * std::min(1.f, 2 * dt);
        up = up * (1 / std::max(len(up), 1e-6f));
        // Yaw is the turn about the vertical, pitch the one about the controller's own left-to-right axis made level. Held overhead, facing down, "up" is the controller's upper edge.
        V3 u = up.z >= 0 ? up : V3{up.x, hypotf(up.y, up.z), 0}, side = V3{1, 0, 0} - u * u.x; float n = len(side);
        V3 d = w * 360; if (float v = len(d); v < 1.5f) d = d * (v / 1.5f);                 // slow trembling fades out, nothing is held back
        yaw -= dot(d, u) * dt; if (n > .25f) pitch += dot(d, side) / n * std::min(1.f, (n - .25f) * 4) * dt;
        if (follows && !told && len(w) > .05f) {                 // do turns per second agree with the orientation that the system works out itself?
            float q = 0; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { float e = s.direction.direction[i][j] - dir.direction[i][j]; q += e * e; }
            ratio_ours += len(w) * 360 * dt; ratio_theirs += 2 * asinf(std::min(1.f, sqrtf(q / 8))) * 57.29578f;
            if (ratio_ours > 90) told = true, say("%s: the first turns are %.0f degrees by the angular velocity, %.0f by the system's orientation; sample a %.3f %.3f %.3f w %.4f %.4f %.4f, %.2f ms, up %.2f %.2f %.2f, offset %.2f %.2f %.2f degrees/s",
                name, ratio_ours, ratio_theirs, a.x, a.y, a.z, s.angular_velocity.x, s.angular_velocity.y, s.angular_velocity.z, dt * 1000, up.x, up.y, up.z, bias.x * 360, bias.y * 360, bias.z * 360);
        }
        dir = s.direction;
    }
    void start(uint64_t t) {
        static int tells = 12; tried = t; HidSixAxisSensorHandle two[2] = {}; Result e = hidGetSixAxisSensorHandles(two, style == HidNpadStyleTag_NpadJoyDual ? 2 : 1, id, style), f = 0;
        if (R_SUCCEEDED(e)) h = two[index], f = hidStartSixAxisSensor(h); ok = R_SUCCEEDED(e) && R_SUCCEEDED(f); if (tells-- > 0) say("motion sensor, %s: handle %x, start %x", name, (unsigned)e, (unsigned)f);
    }
    void poll(uint64_t t) {                                      // all samples since the last call go into yaw and pitch
        yaw = pitch = 0; if (!tried || (!live(t) && t - tried > 5000)) start(t); if (!ok) return;
        HidSixAxisSensorState s[16]; if (!hidGetSixAxisSensorStates(h, s, 1) || !(s[0].attributes & HidSixAxisSensorAttribute_IsConnected)) { primed = false; return; }
        const uint64_t before = read; read = t; if (s[0].sampling_number == last) return; heard = t;
        uint64_t gap = s[0].sampling_number - last; if (s[0].sampling_number < last || t - before > 250) gap = 1, primed = false, n = 0;      // new or long unread: begins here
        size_t have = gap > 1 ? hidGetSixAxisSensorStates(h, s, std::min<uint64_t>(gap, 16)) : 1; if (!have) return;
        uint64_t from = last; if (gap == 1 && !primed) from = s[0].sampling_number - 1; if (step <= 0) step = .005f;
        for (size_t k = have; k-- > 0;) {
            if (s[k].sampling_number <= from) continue; uint64_t lost = s[k].sampling_number - from; from = s[k].sampling_number;
            float dt = s[k].delta_time * 1e-9f; if (lost == 1 && dt >= .001f && dt <= .02f) step += (dt - step) * .1f;
            dt = dt >= .001f && dt <= .1f ? dt : step; sample(s[k], std::max(dt, std::min<uint64_t>(lost, 20) * step * (lost > 1)), lost == 1);      // a sample that was missed turned like the next one
        }
        last = from;
    }
};
static Sensor sensors[4] = {{"console with Joy-Con", HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld, 0}, {"left Joy-Con", HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual, 0}, {"right Joy-Con", HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual, 1}, {"Pro Controller", HidNpadIdType_No1, HidNpadStyleTag_NpadFullKey, 0}};

// The Joy-Con 2's mouse sensor through libounce's Nmouse. Bit 1 of a sample's flags says that the sensor sees a surface. Only the movement counts; the
// pointer that the system moves along is put back to the middle before it meets an edge.
static s32 area_w = 3840, area_h = 2160; static bool mouse_buttons;
struct Mouse {
    const char* name; HidNmouseHandle h; bool there, known, tracked, off_centre; uint64_t last, heard, seen, until, centred; float up_for = 1e6f, settle; int futile, dumps; u32 flags, held; uint64_t dumped;
    float odd; bool told; struct { uint64_t since; long x, y, lost_x, lost_y; int n, lost, jumps, centres; } use;                   // of the present use, for the log
    bool on(uint64_t t) const { return t < until; }
    void poll(uint64_t t, bool edge, float& yaw, float& pitch) {   // edge: the Joy-Con stands on its long side
        held = 0; HidNmouseStateWithDelta s[16]; size_t n = 0; if (!there || R_FAILED(hidGetNmouseStatesWithDelta(h, s, 16, &n))) n = 0;
        n = std::min<size_t>(n, 16); if (n && (!known || s[0].sampling_number < last)) known = true, last = s[0].sampling_number, up_for = 1e6f, heard = t;      // begins here
        long x = 0, y = 0;
        for (size_t k = n; k-- > 0;) if (s[k].sampling_number > last) {
            auto& q = s[k]; last = q.sampling_number; heard = t; float ms = std::clamp(q.delta_time * 1e-6f, 1.f, 20.f); tracked = q.flags & 2; use.n++;
            if (q.flags != flags) { static int tells = 12; if (tells-- > 0) say("mouse, %s: flags %x -> %x", name, flags, q.flags); flags = q.flags; }
            if (!tracked) { up_for += ms; use.lost++; use.lost_x += q.delta_x; use.lost_y += q.delta_y; continue; }
            if (up_for > 60) settle = 30; up_for = 0; if (settle > 0) { settle -= ms; continue; }       // the first moments on the table are no movement of the hand; short gaps while sliding are normal
            if (abs(q.delta_x) > area_w / 8 || abs(q.delta_y) > area_h / 4) { use.jumps++; continue; }    // half a metre in a tenth of a second: the pointer was moved, not the Joy-Con
            if (!edge) { odd += ms; continue; } odd = 0; x += q.delta_x; y += q.delta_y; seen = t;
        }
        if (n && t - heard > 200) tracked = false; if (!n || t - heard > 200) up_for = 1e6f, known = known && n;
        if (odd > 1500 && !told) told = true, say("mouse, %s: sees a surface but does not stand on its edge, so it is not used (JC2_MOUSE = loose leaves this check out)", name);
        const bool was = on(t);
        if (seen == t) until = t + 700; else if (edge && seen && t - seen < 5000 && was) until = std::max(until, t + 300);      // lifted to be set down elsewhere: still a mouse
        if (on(t) && !was) use = {t}; if (!on(t)) { if (use.since) end(t); return; }
        use.x += x; use.y += y; const float scale = 3840.f / area_w; yaw += x * scale * setup().mx; pitch -= y * scale * setup().my;
        if (mouse_buttons && n && t - heard < 100) held = s[0].buttons & 3;
        if (labs(x) + labs(y) > 8 && dumps < 3 && n >= 6 && (!dumped || t - dumped > 5000)) {
            char b[900]; int at = 0; for (size_t k = 6; k-- > 0;) at += snprintf(b + at, sizeof b - at, " [%llu %.1fms at %d,%d by %d,%d wheel %d ? %x buttons %x flags %x]", (unsigned long long)s[k].sampling_number, s[k].delta_time * 1e-6, s[k].x, s[k].y, s[k].delta_x, s[k].delta_y, s[k].wheel_delta_y, s[k].unk_x24, s[k].buttons, s[k].flags);
            dumps++; dumped = t; say("mouse, %s, area %dx%d:%s", name, s[0].width, s[0].height, b);
        }
        if (!n) return; const bool out = s[0].x < area_w / 8 || s[0].x > area_w * 7 / 8 || s[0].y < area_h / 8 || s[0].y > area_h * 7 / 8; if (!out) off_centre = false, futile = 0;
        if (out && futile < 5 && t - centred > 50) {
            if (off_centre) futile++; off_centre = true; centred = t; Result e = hidSetNmousePointerPosition(h, area_w / 2, area_h / 2); use.centres++;
            static int tells = 2; if (R_FAILED(e)) futile = 5; if (tells-- > 0 || futile == 5) say("mouse, %s: pointer at %d,%d put back to the middle: %x%s", name, s[0].x, s[0].y, (unsigned)e, futile == 5 ? "; this has no effect, so it is given up" : "");
        }
    }
    void end(uint64_t t) {
        static int tells = 10; if (use.n && tells-- > 0) say("mouse, %s: used for %.1f s, moved %ld,%ld in %d samples; %d without a surface (%ld,%ld), %d jumps left out, %d times put back to the middle", name, (t - use.since) / 1000., use.x, use.y, use.n, use.lost, use.lost_x, use.lost_y, use.jumps, use.centres);
        use = {};
    }
};
static Mouse mice[2] = {{"left Joy-Con"}, {"right Joy-Con"}};
static bool mouse_start() {
    Result e = 1; for (int k = 0; k < 2 && R_FAILED(e); k++) { if (k) area_w = 1920, area_h = 1080; e = hidInitializeNmouse(nullptr, 0, area_w, area_h, HidNmousePointerType_Default); say("mouse sensors, area %dx%d: %x", area_w, area_h, (unsigned)e); }
    if (R_FAILED(e)) return false;
    HidNmouseButtonConfigJoyLeftJcms l{{1, 2}}; HidNmouseButtonConfigJoyRightJcms r{{1, 2}};                      // L and R are the first mouse button, ZL and ZR the second
    Result a = hidSetNmouseButtonConfigJoyLeftJcms(&l), b = hidSetNmouseButtonConfigJoyRightJcms(&r); mouse_buttons = R_SUCCEEDED(a) && R_SUCCEEDED(b); if (!mouse_buttons) say("mouse buttons: %x %x", (unsigned)a, (unsigned)b); return true;
}
// Turns the camera, and adds the shoulder buttons of a Joy-Con that is used as a mouse to b
static void turn(uint64_t t, u64& b) {
    const Setup& o = setup(); const bool want_mouse = o.mouse != 2, want_gyro = o.gyro != 2; if (!want_mouse && !want_gyro) return;
    static bool first = true, have_mouse; if (first) { first = false; step("mouse"); have_mouse = want_mouse && mouse_start(); step("touch screen"); if (want_gyro) hidInitializeTouchScreen(); }
    step("motion sensor");
    const u32 st = hidGetNpadStyleSet(HidNpadIdType_No1); const bool pair = st & HidNpadStyleTag_NpadJoyDual; Sensor* s = nullptr;
    if (pair) { sensors[1].poll(t); sensors[2].poll(t); s = &sensors[sensors[2].live(t) || !sensors[1].live(t) ? 2 : 1]; }
    else if (st & HidNpadStyleTag_NpadFullKey) (s = &sensors[3])->poll(t);
    else if (padIsHandheld(&ps)) (s = &sensors[0])->poll(t);
    float yaw = 0, pitch = 0; bool mousing = false;
    if (have_mouse) {
        step("mouse samples");
        HidNmouseHandle h[2]; s32 n = 0; if (R_FAILED(hidGetNmouseHandles(h, 2, HidNpadIdType_No1, &n))) n = 0; bool found[2] = {};
        for (int k = 0; k < n && k < 2; k++) { u32 ty = 0; if (R_FAILED(hidGetNmouseTypeSet(h[k], &ty)) || !(ty & (HidNmouseType_JoyLeft | HidNmouseType_JoyRight))) continue; int side = !(ty & HidNmouseType_JoyLeft); if (o.hand && o.hand != side + 1) continue;
            Mouse& m = mice[side]; found[side] = true; if (!m.there || m.h.handle != h[k].handle) { m.there = true; m.known = false; m.h = h[k]; say("mouse sensor of the %s: type %x, handle %llx", m.name, ty, (unsigned long long)h[k].handle); } }
        for (int k = 0; k < 2; k++) { Mouse& m = mice[k]; if (!found[k]) m.there = false; const Sensor& g = sensors[1 + k]; m.poll(t, o.mouse == 1 || !pair || !g.live(t) || !g.primed || fabsf(g.up.x) > .7f, yaw, pitch); mousing |= m.on(t);
            if (m.held & 1) b |= k ? HidNpadButton_R : HidNpadButton_L; if (m.held & 2) b |= k ? HidNpadButton_ZR : HidNpadButton_ZL; }
        static uint64_t since; static bool told; if (!pair || n) since = 0; else if (!since) since = t; else if (!told && t - since > 5000) { told = true; HidNmouseHandle x{}; HidMouseState q{}; Result e = hidGetMergedNmouseHandle(&x); hidInitializeMouse(); svcSleepThread(20000000); size_t c = hidGetMouseStates(&q, 1);
            say("a Joy-Con pair but no mouse sensor (Joy-Con of the first Switch have none); merged %x, plain mouse %d states, attributes %x", (unsigned)e, (int)c, q.attributes); }
    }
    static Sensor* was; if (s && s != was && s->live(t)) say("motion sensor in use: %s (styles %x)", (was = s)->name, st);
    static bool mouse_was; if (mousing != mouse_was) { static int tells = 10; mouse_was = mousing; if (tells-- > 0) say(mousing ? "the Joy-Con is a mouse now" : "the Joy-Con is no mouse any more"); }
    int play = -1;
    if (s && !mousing && want_gyro && (s->yaw || s->pitch)) {
        step("touches"); HidTouchScreenState touch; const bool pause = b & (HidNpadButton_AnySL | HidNpadButton_AnySR) || (padIsHandheld(&ps) && hidGetTouchScreenStates(&touch, 1) && touch.count > 0);
        if (!pause) { play = win_play(); if (play == PLAY_AIM || (play == PLAY_FREE && !o.gyro)) yaw += s->yaw * o.gx, pitch += s->pitch * o.gy; }
    }
    if ((yaw || pitch) && (play < 0 ? win_play() : play) != PLAY_NO) win_look(yaw, pitch);
    step("done"); if (early) early--;
}

// ---- controllers: Joy-Con pair, handheld or Pro Controller ----
static HidVibrationDeviceHandle vib[3][2]; static uint32_t vib_ok;
uint8_t plat_key(const char*) { return 0; }
std::string plat_key_name(uint8_t) { return ""; }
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
    turn(t, b);
    // The game shows an Xbox pad's A, B, X, Y: by default the button with the same letter; by position A is the lower one, B the right, X the left, Y the upper
    const bool pos = setup().position; const u64 ka = pos ? HidNpadButton_B : HidNpadButton_A, kb = pos ? HidNpadButton_A : HidNpadButton_B, kx = pos ? HidNpadButton_Y : HidNpadButton_X, ky = pos ? HidNpadButton_X : HidNpadButton_Y;
    const struct { u64 from; uint16_t to; } M[] = {{HidNpadButton_Up, 1}, {HidNpadButton_Down, 2}, {HidNpadButton_Left, 4}, {HidNpadButton_Right, 8}, {HidNpadButton_Plus, 16}, {HidNpadButton_Minus, 32}, {HidNpadButton_StickL, 64},
        {HidNpadButton_StickR, 128}, {HidNpadButton_L, 256}, {HidNpadButton_R, 512}, {ka, 0x1000}, {kb, 0x2000}, {kx, 0x4000}, {ky, 0x8000}};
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
