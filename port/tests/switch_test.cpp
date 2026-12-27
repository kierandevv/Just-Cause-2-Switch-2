// Runs the unmodified plat_switch.cpp on ARM64 Linux against stand-ins for the console's system calls: sound, controllers, docking, waits,
// files. It shows that the code is right if the system behaves as libounce's headers say, not that it does.
#include "../runtime/plat_switch.cpp"
#include <math.h>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <deque>
#include <thread>
#include <fcntl.h>
static int bad; static void check(bool ok, const char* what) { printf("%s  %s\n", ok ? "ok    " : "FAILED", what); bad += !ok; }
// what the rest of the program would supply
static Pad got; static bool got_on; static int docked_calls, docked_to = -1, quits;
void win_pad(const Pad& p, bool on) { got = p; got_on = on; }
void rt_docked(bool on) { docked_calls++; docked_to = on; }
void rt_quit() { quits++; }
void rt_mark(const char*, uint32_t) {} extern "C" u64 heapGetFreeSize() { return 0; } extern "C" u64 heapGetTotalSize() { return 0; }
// the system
static std::mutex am; static std::deque<AudioOutBuffer*> aq; static std::vector<int16_t> heard; static std::atomic<bool> dock{false}, loop{true}; static u64 held; static HidAnalogStickState sticks[2]; static HidVibrationValue vibrated[2];
static u32 style = HidNpadStyleTag_NpadHandheld; static bool handheld = true; static HidNpadStyleTag asked; static int marks[8]; static int nmarks;
extern "C" {
Result svcWaitForAddress(void* a, u32 type, s64 v, s64 ns) {
    if (type != ArbitrationType_WaitIfEqual) return 1;
    if (*(volatile s32*)a != (s32)v) return 0xfa01; timespec t{ns / 1000000000, ns % 1000000000};
    return syscall(SYS_futex, a, FUTEX_WAIT_PRIVATE, (int)v, ns < 0 ? nullptr : &t, 0, 0) && errno == ETIMEDOUT ? 0xea01 : 0;
}
Result svcSignalToAddress(void* a, u32, s32, s32 n) { syscall(SYS_futex, a, FUTEX_WAKE_PRIVATE, n < 0 ? 1 << 30 : n, 0, 0, 0); return 0; }
void svcSleepThread(s64 ns) { if (ns > 0) usleep(ns / 1000); else sched_yield(); }
Result svcSetThreadCoreMask(Handle, s32, u32) { return 0; } Result svcSetThreadPriority(Handle, u32) { return 0; }
Result audoutInitialize() { return 0; } Result audoutStartAudioOut() { return 0; } u32 audoutGetSampleRate() { return 48000; } u32 audoutGetChannelCount() { return 2; }
void armDCacheFlush(void*, size_t) {}
Result audoutAppendAudioOutBuffer(AudioOutBuffer* b) { std::lock_guard l(am); aq.push_back(b); return 0; }
static u32 play(AudioOutBuffer** o) { std::lock_guard l(am); if (aq.empty()) return 0; *o = aq.front(); aq.pop_front(); auto* s = (int16_t*)(*o)->buffer; heard.insert(heard.end(), s, s + (*o)->data_size / 2); return 1; }
Result audoutWaitPlayFinish(AudioOutBuffer** o, u32* n, u64) { usleep(10667); *n = play(o); return 0; }
Result audoutGetReleasedAudioOutBuffer(AudioOutBuffer** o, u32* n) { *o = nullptr; *n = 0; return 0; }
void padConfigureInput(u32, u32) {} void padInitializeWithMask(PadState*, u64) {}
void padUpdate(PadState* p) { memset(p, 0, sizeof *p); p->style_set = style; p->active_handheld = handheld; p->attributes = HidNpadAttribute_IsConnected; p->active_id_mask = 1; p->buttons_cur = held; p->sticks[0] = sticks[0]; p->sticks[1] = sticks[1]; }
Result hidInitializeVibrationDevices(HidVibrationDeviceHandle* h, s32 n, HidNpadIdType, HidNpadStyleTag t) { for (int k = 0; k < n; k++) h[k].type_value = t; return 0; }
Result hidSendVibrationValues(const HidVibrationDeviceHandle* h, const HidVibrationValue* v, s32) { asked = (HidNpadStyleTag)h[0].type_value; vibrated[0] = v[0]; vibrated[1] = v[1]; return 0; }
bool appletMainLoop() { return loop; } AppletOperationMode appletGetOperationMode() { return dock ? AppletOperationMode_Console : AppletOperationMode_Handheld; }
}
static void pump() { usleep(4000); plat_pump(); }
static void sound(uint32_t rate, uint32_t ch, uint32_t bits, bool flt, const char* name) {      // 440 Hz at half volume, fed as the game does: a bit at a time
    Sound* s = snd_open(rate, ch, bits, flt, false); { std::lock_guard l(am); heard.clear(); }
    uint64_t n = 0; std::vector<uint8_t> b; auto put = [&](uint32_t frames) { b.clear(); for (uint32_t k = 0; k < frames; k++, n++) { double v = .5 * sin(2 * M_PI * 440 * n / rate); for (uint32_t c = 0; c < ch; c++) {
        if (bits == 8) b.push_back((uint8_t)(128 + 127 * v)); else if (bits == 16) { int16_t x = (int16_t)(32767 * v); b.insert(b.end(), (uint8_t*)&x, (uint8_t*)&x + 2); } else if (flt) { float x = (float)v; b.insert(b.end(), (uint8_t*)&x, (uint8_t*)&x + 4); } else { int32_t x = (int32_t)(2147483000. * v); b.insert(b.end(), (uint8_t*)&x, (uint8_t*)&x + 4); } } } snd_put(s, b.data(), b.size()); };
    uint64_t most = 0; for (int k = 0; k < 150; k++) { while (snd_queued(s) < rate / 10 * s->frame) put(rate / 100 + 1); most = std::max(most, snd_queued(s)); usleep(5000); }
    std::vector<int16_t> h; { std::lock_guard l(am); h = heard; } size_t a = h.size() / 4 & ~1ull, e = h.size() & ~1ull; int cross = 0, peak = 0, jump = 0; bool same = true;
    for (size_t k = a + 2; k < e; k += 2) { cross += h[k - 2] < 0 && h[k] >= 0; peak = std::max(peak, abs(h[k])); jump = std::max(jump, abs(h[k] - h[k - 2])); same &= h[k] == h[k + 1]; }
    double hz = cross / ((e - a) / 2 / 48000.); char t[200]; snprintf(t, sizeof t, "sound %s: %.1f Hz (440), peak %d (16383), largest step %d (<1100), both sides the same: %d", name, hz, peak, jump, same);
    check(e > 40000 && fabs(hz - 440) < 4 && peak > 15800 && peak < 16700 && jump < 1100 && same, t); snd_close(s);
}
int main() {
    plat_pump(); check(docked_calls == 0, "no docking message at the start");
    dock = true; pump(); check(docked_calls == 1 && docked_to == 1, "docking is reported once"); pump(); check(docked_calls == 1, "and not again"); dock = false; pump(); check(docked_calls == 2 && docked_to == 0, "undocking is reported");
    const struct { u64 b; int x, l, r; const char* n; } B[] = {{HidNpadButton_B, 0x1000, 0, 0, "lower = A"}, {HidNpadButton_A, 0x2000, 0, 0, "right = B"}, {HidNpadButton_Y, 0x4000, 0, 0, "left = X"}, {HidNpadButton_X, 0x8000, 0, 0, "upper = Y"}, {HidNpadButton_Plus, 0x10, 0, 0, "+ = Start"},
        {HidNpadButton_Minus, 0x20, 0, 0, "- = Back"}, {HidNpadButton_L, 0x100, 0, 0, "L"}, {HidNpadButton_R, 0x200, 0, 0, "R"}, {HidNpadButton_ZL, 0, 255, 0, "ZL = left trigger"}, {HidNpadButton_ZR, 0, 0, 255, "ZR = right trigger"}, {HidNpadButton_StickL, 0x40, 0, 0, "left stick click"},
        {HidNpadButton_StickR, 0x80, 0, 0, "right stick click"}, {HidNpadButton_Up, 1, 0, 0, "up"}, {HidNpadButton_Down, 2, 0, 0, "down"}, {HidNpadButton_Left, 4, 0, 0, "left"}, {HidNpadButton_Right, 8, 0, 0, "right"}};
    for (auto& b : B) { held = b.b; pump(); check(got_on && got.buttons == b.x && got.lt == b.l && got.rt == b.r, b.n); } held = 0;
    sticks[0] = {-32768, 32767}; sticks[1] = {1000, -2000}; pump(); check(got.lx == -32767 && got.ly == 32767 && got.rx == 1000 && got.ry == -2000 && !got.buttons, "sticks, up is positive"); sticks[0] = sticks[1] = {}; pump();
    plat_rumble(65535, 0); check(asked == HidNpadStyleTag_NpadHandheld && vibrated[0].amp_low == 1 && vibrated[0].amp_high == 0, "rumble handheld");
    handheld = false; style = HidNpadStyleTag_NpadFullKey; pump(); plat_rumble(0, 65535); check(asked == HidNpadStyleTag_NpadFullKey && vibrated[1].amp_high == 1, "rumble Pro Controller"); style = HidNpadStyleTag_NpadJoyDual; pump(); plat_rumble(1, 1); check(asked == HidNpadStyleTag_NpadJoyDual, "rumble Joy-Con pair");
    loop = false; pump(); check(quits == 1, "closing the program is passed on"); loop = true;
    uint32_t w = 5; auto t0 = plat_ms(); check(!os_wait(&w, 5, 50) && plat_ms() - t0 >= 45, "a wait ends by time"); check(os_wait(&w, 4, 1000), "no wait when the word has changed");
    std::thread th([&] { usleep(30000); __atomic_store_n(&w, 6, __ATOMIC_SEQ_CST); os_wake(&w, true); }); t0 = plat_ms(); check(os_wait(&w, 5, 5000) && plat_ms() - t0 < 2000, "a wait ends by a wake"); th.join();
    { std::atomic<int> ran{0}; for (int k = 0; k < 300; k++) { os_thread([&] { ran++; }, 32 << 20); if (k % 20 == 19) usleep(20000); } usleep(200000); size_t left = ended_threads.size(); check(ran == 300 && left < 40, "300 threads run, and those that ended are cleaned up"); }
    { static size_t got_n; pthread_t t; pthread_create(&t, nullptr, [](void*) -> void* { pthread_attr_t a; pthread_getattr_np(pthread_self(), &a); pthread_attr_getstacksize(&a, &got_n); return nullptr; }, nullptr); pthread_join(t, nullptr); check(got_n >= 1 << 20, "threads without a wish get 1 MB of stack or more"); }
    { HostLock l; long n = 0; std::vector<std::thread> v; for (int k = 0; k < 6; k++) v.emplace_back([&] { for (int j = 0; j < 20000; j++) { std::lock_guard g(l); n++; } }); for (auto& x : v) x.join(); check(n == 120000, "locks between six threads"); }
    { FILE* f = fopen("/tmp/nx_a", "wb"); for (int k = 0; k < 100000; k++) fwrite(&k, 4, 1, f); fclose(f); f = fopen("/tmp/nx_b", "wb"); fputs("old", f); fclose(f); int fd = open("/tmp/nx_a", O_RDONLY); std::atomic<int> wrong{0}; std::vector<std::thread> v;
      for (int k = 0; k < 4; k++) v.emplace_back([&, k] { for (int j = 0; j < 500; j++) { int b[64], at = (j * 7919 + k * 31) % 99000; if (os_read_at(fd, b, 256, at * 4ull) != 256 || b[0] != at || b[63] != at + 63) wrong++; } }); for (auto& x : v) x.join();
      int b[4]; check(!wrong && os_read_at(fd, b, 16, 399992) == 8 && os_read_at(fd, b, 16, 500000) == 0, "reads from four threads, at the end and past it"); close(fd); check(os_replace("/tmp/nx_a", "/tmp/nx_b") && access("/tmp/nx_a", F_OK) && !access("/tmp/nx_b", F_OK), "a file replaces another (saves)"); unlink("/tmp/nx_b"); }
    sound(48000, 2, 16, false, "48000 Hz 16 bit stereo"); sound(44100, 2, 16, false, "44100 Hz 16 bit stereo"); sound(24000, 1, 16, false, "24000 Hz 16 bit mono"); sound(44100, 2, 32, true, "44100 Hz float stereo"); sound(22050, 1, 8, false, "22050 Hz 8 bit mono");
    printf("%d failed\n", bad); fflush(stdout); _exit(bad != 0);
}
