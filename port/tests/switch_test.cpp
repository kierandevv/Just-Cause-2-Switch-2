// Runs the unmodified plat_switch.cpp on ARM64 Linux against stand-ins for the console's system calls: sound, controllers, docking, waits,
// files, the motion sensor and the Joy-Con 2 mouse. The settings of jc2.ini are read once, so each set of them is a part of its own (see main). It shows that the code is right if the system behaves as libounce's headers say, not that it does.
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
static int play = PLAY_FREE; static double yaw, pitch, largest; static int looks; int win_play() { return play; }
void win_look(float x, float y) { yaw += x; pitch += y; looks++; largest = std::max({largest, fabs((double)x), fabs((double)y)}); }
void rt_mark(const char*, uint32_t) {} extern "C" u64 heapGetFreeSize() { return 0; } extern "C" u64 heapGetTotalSize() { return 0; }
// The clock, in the console's units of 32 ns. The parts about input have one that only the test moves, so nothing in them depends on the computer's speed
static u64 made_up; extern "C" u64 test_clock() { if (made_up) return made_up / 32; timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (t.tv_sec * 1000000000ull + t.tv_nsec) / 32; }
static void pass(double ms) { if (made_up) made_up += (u64)(ms * 1e6); else usleep((unsigned)(ms * 1000)); }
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
static u32 played(AudioOutBuffer** o) { std::lock_guard l(am); if (aq.empty()) return 0; *o = aq.front(); aq.pop_front(); auto* s = (int16_t*)(*o)->buffer; heard.insert(heard.end(), s, s + (*o)->data_size / 2); return 1; }
Result audoutWaitPlayFinish(AudioOutBuffer** o, u32* n, u64) { usleep(10667); *n = played(o); return 0; }
Result audoutGetReleasedAudioOutBuffer(AudioOutBuffer** o, u32* n) { *o = nullptr; *n = 0; return 0; }
void padConfigureInput(u32, u32) {} void padInitializeWithMask(PadState*, u64) {}
void padUpdate(PadState* p) { memset(p, 0, sizeof *p); p->style_set = style; p->active_handheld = handheld; p->attributes = HidNpadAttribute_IsConnected; p->active_id_mask = 1; p->buttons_cur = held; p->sticks[0] = sticks[0]; p->sticks[1] = sticks[1]; }
Result hidInitializeVibrationDevices(HidVibrationDeviceHandle* h, s32 n, HidNpadIdType, HidNpadStyleTag t) { for (int k = 0; k < n; k++) h[k].type_value = t; return 0; }
Result hidSendVibrationValues(const HidVibrationDeviceHandle* h, const HidVibrationValue* v, s32) { asked = (HidNpadStyleTag)h[0].type_value; vibrated[0] = v[0]; vibrated[1] = v[1]; return 0; }
// Motion sensors: [handheld, left, right, Pro Controller]. The service keeps the last 16 samples.
static u32 npad1; u32 hidGetNpadStyleSet(HidNpadIdType) { return npad1; }
struct Six { std::deque<HidSixAxisSensorState> q; u64 n = 100; bool on = true; int starts = 0; }; static Six six[4]; static bool six_fails;
Result hidGetSixAxisSensorHandles(HidSixAxisSensorHandle* h, s32 n, HidNpadIdType id, HidNpadStyleTag st) { if (six_fails || (n == 2) != (st == HidNpadStyleTag_NpadJoyDual)) return 0xcafe; for (int k = 0; k < n; k++) h[k].type_value = 1000 + (id == HidNpadIdType_Handheld ? 0 : st == HidNpadStyleTag_NpadFullKey ? 3 : 1 + k); return 0; }
Result hidStartSixAxisSensor(HidSixAxisSensorHandle h) { six[h.type_value - 1000].starts++; return 0; }
size_t hidGetSixAxisSensorStates(HidSixAxisSensorHandle h, HidSixAxisSensorState* s, size_t n) { Six& x = six[h.type_value - 1000]; n = std::min(n, x.q.size()); for (size_t k = 0; k < n; k++) s[k] = x.q[k]; return n; }
static s32 fingers; void hidInitializeTouchScreen() {} size_t hidGetTouchScreenStates(HidTouchScreenState* s, size_t) { s->count = fingers; return 1; }
void hidInitializeMouse() {} size_t hidGetMouseStates(HidMouseState*, size_t) { return 0; }
// Joy-Con 2 mouse sensors: the pointer stays inside its area and, the worse case, so does the movement that is reported
struct Nm { std::deque<HidNmouseStateWithDelta> q; u64 n = 50, handle; bool there; int x, y; }; static Nm nm[2] = {{{}, 50, 0xa1}, {{}, 50, 0xb2}}; static int nm_fail, nm_w, nm_h, nm_inits, nm_sets; static bool set_shows;
Result hidInitializeNmouse(void*, size_t, s32 w, s32 h, HidNmousePointerType) { if (nm_inits++ < nm_fail) return 0xbad; nm_w = w; nm_h = h; for (Nm& m : nm) m.x = w / 2, m.y = h / 2; return 0; }
Result hidGetNmouseHandles(HidNmouseHandle* h, s32 n, HidNpadIdType, s32* out) { *out = 0; for (Nm& m : nm) if (m.there && *out < n) h[(*out)++].handle = m.handle; return 0; }
Result hidGetNmouseTypeSet(HidNmouseHandle h, u32* t) { *t = h.handle >> 4 == 0xa ? HidNmouseType_JoyLeft : HidNmouseType_JoyRight; return 0; }
Result hidGetNmouseStatesWithDelta(HidNmouseHandle h, HidNmouseStateWithDelta* s, size_t n, size_t* out) { for (Nm& m : nm) if (m.there && m.handle == h.handle) { *out = std::min(n, m.q.size()); std::copy_n(m.q.begin(), *out, s); return 0; } return HID_NMOUSE_RESULT_INVALID_HANDLE; }
Result hidGetMergedNmouseHandle(HidNmouseHandle*) { return HID_NMOUSE_RESULT_NO_DEVICE; }
static void nm_put(Nm& m, int x, int y, bool surface, u32 buttons) { int a = std::clamp(m.x + x, 0, nm_w - 1), b = std::clamp(m.y + y, 0, nm_h - 1); HidNmouseStateWithDelta s{5000000, ++m.n, a, b, a - m.x, b - m.y, nm_w, nm_h}; s.buttons = buttons; s.flags = surface ? 3 : 1; m.x = a; m.y = b; m.q.push_front(s); if (m.q.size() > 16) m.q.pop_back(); }
Result hidSetNmousePointerPosition(HidNmouseHandle h, s32 x, s32 y) { nm_sets++; for (Nm& m : nm) if (m.handle == h.handle) { if (set_shows) nm_put(m, x - m.x, y - m.y, true, 0); else m.x = x, m.y = y; } return 0; }
static Result cfg(const u8* s) { return s[0] == 1 && s[1] == 2 ? 0 : 1; } Result hidSetNmouseButtonConfigJoyLeftJcms(const HidNmouseButtonConfigJoyLeftJcms* c) { return cfg(c->selectors); } Result hidSetNmouseButtonConfigJoyRightJcms(const HidNmouseButtonConfigJoyRightJcms* c) { return cfg(c->selectors); }
bool appletMainLoop() { return loop; } AppletOperationMode appletGetOperationMode() { return dock ? AppletOperationMode_Console : AppletOperationMode_Handheld; }
}
static void pump() { pass(4); plat_pump(); }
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
// ---- a controller in the hand: its attitude, from which the sensor's samples follow ----
struct D3 { double x, y, z; }; static double at[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};      // the controller's axes in the world, as rows; the world's z is up
static D3 offset, noise; static unsigned seed = 1; static double wobble() { double v = 0; for (int k = 0; k < 12; k++) v += (seed = seed * 1103515245 + 12345) / 4294967296.; return v - 6; }
static void hold(double lean_back, double roll) {              // degrees from lying flat, then about the axis through the shoulder buttons
    double a = lean_back * M_PI / 180, b = roll * M_PI / 180; D3 x{1, 0, 0}, y{0, cos(a), sin(a)}, z{0, -sin(a), cos(a)};
    D3 r{x.x * cos(b) - z.x * sin(b), x.y * cos(b) - z.y * sin(b), x.z * cos(b) - z.z * sin(b)}, q{x.x * sin(b) + z.x * cos(b), x.y * sin(b) + z.y * cos(b), x.z * sin(b) + z.z * cos(b)}; D3 v[3] = {r, y, q}; for (int k = 0; k < 3; k++) at[k][0] = v[k].x, at[k][1] = v[k].y, at[k][2] = v[k].z;
}
static void rotate(D3 w, double deg) { double a = deg * M_PI / 180, c = cos(a), s = sin(a); for (auto& r : at) { D3 v{r[0], r[1], r[2]}; double d = (w.x * v.x + w.y * v.y + w.z * v.z) * (1 - c); r[0] = v.x * c + (w.y * v.z - w.z * v.y) * s + w.x * d; r[1] = v.y * c + (w.z * v.x - w.x * v.z) * s + w.y * d; r[2] = v.z * c + (w.x * v.y - w.y * v.x) * s + w.z * d; } }
static void six_put(int k, D3 w, double dps, bool lost = false) {      // one sample of 5 ms: turning at dps about w, an axis in the world
    Six& x = six[k]; rotate(w, dps * .005); x.n++; if (lost) return; HidSixAxisSensorState s{}; s.delta_time = 5000000; s.sampling_number = x.n; s.attributes = x.on;
    auto in = [&](int i, double a, double b, double c) { return at[i][0] * a + at[i][1] * b + at[i][2] * c; };
    s.angular_velocity = {(float)((in(0, w.x, w.y, w.z) * dps + offset.x + noise.x * wobble()) / 360), (float)((in(1, w.x, w.y, w.z) * dps + offset.y + noise.x * wobble()) / 360), (float)((in(2, w.x, w.y, w.z) * dps + offset.z + noise.x * wobble()) / 360)};
    s.acceleration = {(float)(-at[0][2] + noise.y * wobble()), (float)(-at[1][2] + noise.y * wobble()), (float)(-at[2][2] + noise.y * wobble())}; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) s.direction.direction[i][j] = at[i][j];
    x.q.push_front(s); if (x.q.size() > 16) x.q.pop_back();
}
static void clear() { yaw = pitch = largest = 0; looks = 0; }
static void tick() { pass(2.5); plat_pump(); }
static const D3 UP{0, 0, 1};
static void turn_by(int k, D3 w, double deg, double secs = .4, int each = 1) { int n = (int)(secs / .005); for (int j = 0; j < n; j++) { six_put(k, w, deg / secs); if (j % each == each - 1) tick(); } tick(); tick(); }
static void still(int k, double secs) { turn_by(k, UP, 0, secs, 3); }
static void line(const char* what, double y, double p, double tol = .6) { char t[300]; snprintf(t, sizeof t, "%s: %.2f %.2f (%.2f %.2f)", what, yaw, pitch, y, p); check(fabs(yaw - y) < tol && fabs(pitch - p) < tol, t); clear(); }
static void styles(u32 st, bool hh) { npad1 = st; style = hh ? HidNpadStyleTag_NpadHandheld : st; handheld = hh; }
static const D3 X{1, 0, 0};
static void gyro() {
    styles(0, true); still(0, .1); clear();
    const struct { double lean, roll; const char* n; } G[] = {{0, 0, "flat"}, {45, 0, "leaning back 45"}, {90, 0, "upright"}, {60, 30, "leaning 60 and tilted 30"}, {40, -50, "leaning 40 and tilted -50"}};
    for (auto& g : G) { char t[100]; pass(260); hold(g.lean, g.roll); still(0, .1); clear();
        turn_by(0, UP, -90); snprintf(t, sizeof t, "%s, 90 degrees to the right", g.n); line(t, 90, 0); turn_by(0, UP, 30); snprintf(t, sizeof t, "%s, 30 to the left", g.n); line(t, -30, 0); }
    pass(260); hold(45, 0); still(0, .1); clear(); turn_by(0, X, 25); line("tilting up by 25", 0, 25); turn_by(0, X, -40); line("tilting down by 40", 0, -40);
    hold(130, 0); pass(260); still(0, .1); clear(); turn_by(0, {at[1][0], at[1][1], at[1][2]}, -20); line("held overhead, 20 to the right about its own long axis (roughly)", 20, 0, 2.5);
    pass(260); hold(45, 0); still(0, .1); clear(); turn_by(0, UP, -60, .4, 10); line("60 to the right, read every 50 ms", 60, 0);
    for (int k = 0; k < 80; k++) { six_put(0, UP, -150, k % 4 == 1 || k % 4 == 2); tick(); } tick(); line("every second pair of samples dropped", 60, 0, 1.2);
    for (int k = 0; k < 20; k++) { six_put(0, UP, -200); tick(); tick(); tick(); } line("samples read again and again count once", 20, 0);
    six[0].n += 5000; six_put(0, UP, -200); tick(); { bool ok = fabs(yaw) < 25; char t[80]; snprintf(t, sizeof t, "a leap in the numbering is no leap of the camera: %.1f", yaw); check(ok, t); } clear();
    six[0].n = 3; six[0].q.clear(); six_put(0, UP, 0); tick(); turn_by(0, UP, -30); line("numbering that begins anew", 30, 0, 1.2);
    play = PLAY_NO; turn_by(0, UP, -90); check(!looks, "nothing in menus"); play = PLAY_FREE; tick(); line("and nothing is made up for afterwards", 0, 0); play = PLAY_AIM; turn_by(0, UP, -10); line("aiming", 10, 0); play = PLAY_FREE;
    fingers = 1; turn_by(0, UP, -50); line("a finger on the screen pauses it", 0, 0); fingers = 0; turn_by(0, UP, -10); line("and lifting the finger goes on", 10, 0);
    { HidSixAxisSensorState s = six[0].q[0]; s.sampling_number = ++six[0].n; s.angular_velocity.y = NAN; six[0].q.push_front(s); tick(); check(isfinite(yaw) && isfinite(pitch) && fabs(yaw) < 1, "a broken sample does no harm"); turn_by(0, UP, -10); line("nor later", 10, 0); }
}
static void drift() {
    styles(HidNpadStyleTag_NpadFullKey, false); hold(30, 0); offset = {.5, -.4, .6}; noise = {.08, .003}; still(3, 3); double a = yaw, b = pitch; clear(); still(3, 6); char t[200];
    snprintf(t, sizeof t, "at rest with an offset of 0.9 degrees/s: %.2f %.2f in the first 3 s, %.3f %.3f in the next 6", a, b, yaw, pitch); check(hypot(a, b) < 2 && hypot(yaw, pitch) < .1, t); clear();
    turn_by(3, UP, -90, 1, 3); line("90 to the right after it", 90, 0, 1); for (int k = 0; k < 3; k++) turn_by(3, UP, 4, .5, 3), turn_by(3, UP, -8, .5, 3); line("slow turns are not taken for an offset", 12, 0, 1); turn_by(3, UP, -90, .5, 3); line("90 to the right again", 90, 0, 1);
}
static void sources() {
    noise = {}; offset = {}; hold(45, 0); styles(0, true); still(0, .1); clear(); turn_by(0, UP, -20); line("handheld", 20, 0);
    dock = true; styles(HidNpadStyleTag_NpadJoyDual, false); for (int k = 0; k < 20; k++) six_put(1, UP, 0), six_put(2, UP, 0), tick(); check(looks == 0, "docking and taking the Joy-Con off: no leap"); clear();
    for (int k = 0; k < 80; k++) { six_put(2, UP, -50); rotate(UP, .25); six_put(1, UP, 300); rotate(UP, -1.5); tick(); } line("a pair: the right one counts", 20, 0);
    turn_by(2, UP, 0, .1); six[2].on = false; for (int k = 0; k < 160; k++) six_put(2, UP, 0), six_put(1, UP, 0), tick(); clear(); turn_by(1, UP, -20); line("right one gone: the left one counts", 20, 0);
    six[2].on = true; for (int k = 0; k < 20; k++) six_put(2, UP, 0), tick(); check(looks == 0, "right one back: no leap"); turn_by(2, UP, -20); line("and it counts again", 20, 0);
    styles(HidNpadStyleTag_NpadFullKey, false); still(3, .1); check(looks == 0, "Pro Controller: no leap"); turn_by(3, UP, -20); line("Pro Controller", 20, 0); styles(0, false); six[3].q.clear(); for (int k = 0; k < 5; k++) tick(); check(looks == 0, "nothing connected"); int was = six[3].starts;
    styles(HidNpadStyleTag_NpadFullKey, false); for (int k = 0; k < 2400 && six[3].starts == was; k++) tick(); check(six[3].starts == was + 1, "a sensor that stays silent is started again"); still(3, .1); clear(); turn_by(3, UP, -20); line("reconnected", 20, 0);
    dock = false; styles(0, true); still(0, .1); check(looks == 0, "back to handheld: no leap"); turn_by(0, UP, -20); line("handheld again", 20, 0);
}
// ---- a Joy-Con 2 on a table. One sample of 5 ms for the pair: moving x, y counts; edge: it stands on its long side ----
static void slide(int side, int n, int x, int y, bool surface = true, u32 buttons = 0) { for (int k = 0; k < n; k++) { nm_put(nm[side], x, y, surface, buttons); six_put(2 - !side, UP, 0); six_put(1 + !side, UP, 0); if (k % 2) tick(); } tick(); tick(); }
static void shake(int side, int n, bool surface) { for (int k = 0; k < n; k++) nm_put(nm[side], 0, 0, surface, 0), six_put(1 + side, UP, 200), six_put(2 - side, UP, 0), tick(); }
static void pair_on_table() { npad1 = style = HidNpadStyleTag_NpadJoyDual; handheld = false; hold(0, -90); for (Nm& m : nm) m.there = true; for (int k = 0; k < 10; k++) nm_put(nm[0], 0, 0, false, 0), nm_put(nm[1], 0, 0, false, 0), six_put(1, UP, 0), six_put(2, UP, 0), tick(); clear(); }
static void mouse() {
    pair_on_table(); check(nm_w == 3840 && looks == 0, "the pair is there, nothing moves"); slide(1, 10, 0, 0); check(!looks, "set down: no leap"); slide(1, 50, 4, 0); line("200 counts to the right", 12, 0, .01); slide(1, 50, 0, -4); line("200 counts away from the player", 0, 12, .01); slide(1, 20, -5, 5); line("back and to the left", -6, -6, .01);
    shake(1, 20, true); line("the motion sensor is quiet meanwhile", 0, 0, .001);
    held = HidNpadButton_ZR | HidNpadButton_A; sticks[1] = {5000, 0}; slide(1, 4, 2, 0); check(got.rt == 255 && got.buttons == 0x1000 && got.rx == 5000, "trigger, buttons and stick work on"); held = 0; sticks[1] = {}; clear();
    slide(1, 4, 1, 0, true, 1); check(got.buttons == 0x200 && !got.rt, "R known only to the mouse sensor"); slide(1, 4, 1, 0, true, 2); check(got.rt == 255 && !got.buttons, "ZR as well"); slide(1, 4, 0, 0); check(!got.rt && !got.buttons, "and let go"); clear();
    slide(1, 6, 4, 0); slide(1, 4, 0, 0, false); slide(1, 6, 4, 0); line("a gap of 20 ms while sliding costs nothing", 2.88, 0, .01);
    slide(1, 40, 30, 20, false); line("lifted: what it reports does not count", 0, 0, .001); slide(1, 5, 50, 50); check(!looks, "setting it down again: no leap"); slide(1, 40, 4, 0); check(yaw > 9 && yaw <= 9.61, "and on it goes"); clear(); shake(1, 40, false); line("lifted, still on its edge: the motion sensor stays quiet", 0, 0, .001);
    { slide(1, 10, 0, 0); clear(); int before = nm_sets; slide(1, 700, 12, 0); line("8400 counts, more than two areas wide", 504, 0, .01); slide(1, 400, 0, 10); line("4000 counts down", 0, -240, .01); char t[80]; snprintf(t, sizeof t, "the pointer was put back %d times", nm_sets - before); check(nm_sets - before >= 4 && nm_sets - before < 20, t); }
    set_shows = true; slide(1, 700, -12, 0); { char t[120]; snprintf(t, sizeof t, "the same if putting it back shows up as movement: %.1f (-504), largest step %.2f", yaw, largest); check(fabs(yaw + 504) < 504 * .02 && largest < 4, t); } clear(); set_shows = false;
    play = PLAY_NO; slide(1, 40, 5, 0); check(!looks, "nothing in menus"); play = PLAY_AIM; slide(1, 40, 5, 0); line("aiming", 12, 0, .01); play = PLAY_FREE;
    slide(1, 4, 0, 0, false); hold(45, 0); for (int k = 0; k < 340; k++) nm_put(nm[1], 0, 0, false, 0), six_put(1, UP, 0), six_put(2, UP, 0), tick(); check(!looks, "picked up: no leap"); shake(1, 40, false); line("in the hand again: the motion sensor turns the camera", -40, 0, 2.5);
    for (int k = 0; k < 100; k++) nm_put(nm[1], 9, 9, true, 0), six_put(1, UP, 0), six_put(2, UP, 0), tick(); line("a hand over the sensor while it is held as usual", 0, 0, .001);
    hold(0, 90); for (int k = 0; k < 150; k++) six_put(1, UP, 0), six_put(2, UP, 0), nm_put(nm[0], 0, 0, true, 0), tick(); clear(); slide(0, 50, 4, 0); line("the left one as the mouse", 12, 0, .01); slide(0, 4, 0, 0, true, 2); check(got.lt == 255, "its ZL"); slide(0, 4, 0, 0); clear();
    nm[0].there = false; for (int k = 0; k < 5; k++) tick(); nm[0].there = true; nm[0].handle = 0xa7; nm[0].n = 7; nm[0].q.clear(); nm_put(nm[0], 700, 0, true, 0); tick(); check(!looks, "disconnected and back with a new handle: no leap"); slide(0, 16, 4, 0); check(yaw > 1.9 && yaw < 4, "and it works again"); clear();
    nm[0].q.clear(); nm[1].there = nm[0].there = false; styles(0, true); hold(45, 0); pass(750); still(0, .1); check(!looks, "to handheld: no leap"); turn_by(0, UP, -20); line("handheld", 20, 0);
}
static bool part(const char* name, const char* want, std::initializer_list<const char*> env = {}) { if (strcmp(name, want)) return false; for (const char* e : env) putenv((char*)e); return true; }
int main(int argc, char** argv) {
    const char* w = argc > 1 ? argv[1] : ""; bool known = false; auto is = [&](const char* n, std::initializer_list<const char*> env = {}) { bool r = part(n, w, env); known |= r; return r; };
    if (strcmp(w, "system") && strcmp(w, "sound")) made_up = 1000000000;
    const std::initializer_list<const char*> ONE = {"JC2_GYRO_YAW=1", "JC2_GYRO_PITCH=1", "JC2_SWAP_AB=0"};
    if (const bool pos = is("position", {"JC2_BUTTONS=position", "JC2_GYRO=off", "JC2_MOUSE=off"}); pos || is("labels", {"JC2_SWAP_AB=0"})) {      // the old setting may still be on the card and means nothing now
        plat_pump(); check(docked_calls == 0, "no docking message at the start");
        dock = true; pump(); check(docked_calls == 1 && docked_to == 1, "docking is reported once"); pump(); check(docked_calls == 1, "and not again"); dock = false; pump(); check(docked_calls == 2 && docked_to == 0, "undocking is reported");
        const struct { u64 b; int x, l, r; const char* n; } B[] = {{HidNpadButton_A, pos ? 0x2000 : 0x1000, 0, 0, pos ? "right (A) = B" : "A = A"}, {HidNpadButton_B, pos ? 0x1000 : 0x2000, 0, 0, pos ? "lower (B) = A" : "B = B"}, {HidNpadButton_X, pos ? 0x8000 : 0x4000, 0, 0, pos ? "upper (X) = Y" : "X = X"}, {HidNpadButton_Y, pos ? 0x4000 : 0x8000, 0, 0, pos ? "left (Y) = X" : "Y = Y"}, {HidNpadButton_Plus, 0x10, 0, 0, "+ = Start"},
            {HidNpadButton_Minus, 0x20, 0, 0, "- = Back"}, {HidNpadButton_L, 0x100, 0, 0, "L"}, {HidNpadButton_R, 0x200, 0, 0, "R"}, {HidNpadButton_ZL, 0, 255, 0, "ZL = left trigger"}, {HidNpadButton_ZR, 0, 0, 255, "ZR = right trigger"}, {HidNpadButton_StickL, 0x40, 0, 0, "left stick click"},
            {HidNpadButton_StickR, 0x80, 0, 0, "right stick click"}, {HidNpadButton_Up, 1, 0, 0, "up"}, {HidNpadButton_Down, 2, 0, 0, "down"}, {HidNpadButton_Left, 4, 0, 0, "left"}, {HidNpadButton_Right, 8, 0, 0, "right"}};
        for (auto& b : B) { held = b.b; pump(); check(got_on && got.buttons == b.x && got.lt == b.l && got.rt == b.r, b.n); } held = 0;
        sticks[0] = {-32768, 32767}; sticks[1] = {1000, -2000}; pump(); check(got.lx == -32767 && got.ly == 32767 && got.rx == 1000 && got.ry == -2000 && !got.buttons, "sticks, up is positive"); sticks[0] = sticks[1] = {}; pump();
        plat_rumble(65535, 0); check(asked == HidNpadStyleTag_NpadHandheld && vibrated[0].amp_low == 1 && vibrated[0].amp_high == 0, "rumble handheld");
        handheld = false; style = HidNpadStyleTag_NpadFullKey; pump(); plat_rumble(0, 65535); check(asked == HidNpadStyleTag_NpadFullKey && vibrated[1].amp_high == 1, "rumble Pro Controller"); style = HidNpadStyleTag_NpadJoyDual; pump(); plat_rumble(1, 1); check(asked == HidNpadStyleTag_NpadJoyDual, "rumble Joy-Con pair");
        loop = false; pump(); check(quits == 1, "closing the program is passed on"); loop = true;
        check(pos ? !nm_inits && !six[0].starts : nm_inits == 1 && six[0].starts, pos ? "sensors stay off if they are not wanted" : "sensors are on without jc2.ini");
    }
    if (is("gyro", ONE)) gyro();
    if (is("drift", ONE)) drift();
    if (is("sources", ONE)) sources();
    if (is("mouse", ONE)) mouse();
    if (is("aim", {"JC2_GYRO=aim", "JC2_GYRO_YAW=2", "JC2_GYRO_PITCH=-0.5", "JC2_MOUSE_HAND=left", "JC2_MOUSE_YAW=-0.1", "JC2_MOUSE_PITCH=0.02"})) {
        styles(0, true); hold(45, 0); still(0, .1); clear(); turn_by(0, UP, -20); line("only while aiming: not in free play", 0, 0); play = PLAY_AIM; turn_by(0, UP, -20); line("aiming, twice as fast", 40, 0); turn_by(0, UP, 40); clear(); turn_by(0, X, 20); line("up and down turned round, half as fast", 0, -10); play = PLAY_FREE;
        pair_on_table(); slide(1, 40, 5, 5); line("the right one is not to be a mouse", 0, 0, .001); hold(0, 90); slide(0, 10, 0, 0); for (int k = 0; k < 100; k++) six_put(1, UP, 0), six_put(2, UP, 0), tick(); clear(); slide(0, 20, 0, 0); clear(); slide(0, 50, 2, 2); line("the left one is, turned round", -10, -2, .01);
    }
    if (is("loose", {"JC2_MOUSE=loose", "JC2_GYRO=off"})) { pair_on_table(); hold(45, 0); slide(1, 100, 0, 0); clear(); slide(1, 50, 4, 0); line("without the check of how it stands", 12, 0, .01); for (Six& x : six) x.on = false; slide(1, 100, 0, 0); clear(); slide(1, 50, 4, 0); line("and without a motion sensor", 12, 0, .01); }
    if (is("nogyro", {"JC2_GYRO=off", "JC2_BUTTONS=nonsense"})) { styles(0, true); hold(45, 0); turn_by(0, UP, -90); check(!looks, "motion sensor off"); held = HidNpadButton_A; pump(); check(got.buttons == 0x1000, "an unknown word means the default"); held = 0; pair_on_table(); slide(1, 10, 0, 0); clear(); slide(1, 50, 4, 0); line("the mouse works by itself", 12, 0, .01); }
    if (is("failing")) { nm_fail = 1; pair_on_table(); check(nm_w == 1920, "the smaller area if the system refuses the large one"); slide(1, 10, 0, 0); clear(); slide(1, 50, 4, 0); line("which counts twice", 24, 0, .01); }
    if (is("broken")) { nm_fail = 9; six_fails = true; pair_on_table(); slide(1, 40, 5, 5); shake(1, 40, true); held = HidNpadButton_A; pump(); check(!looks && got.buttons == 0x1000, "neither sensor: the buttons work on"); }
    if (is("system")) {
        uint32_t w = 5; auto t0 = plat_ms(); check(!os_wait(&w, 5, 50) && plat_ms() - t0 >= 45, "a wait ends by time"); check(os_wait(&w, 4, 1000), "no wait when the word has changed");
        std::thread th([&] { usleep(30000); __atomic_store_n(&w, 6, __ATOMIC_SEQ_CST); os_wake(&w, true); }); t0 = plat_ms(); check(os_wait(&w, 5, 5000) && plat_ms() - t0 < 2000, "a wait ends by a wake"); th.join();
        { std::atomic<int> ran{0}; for (int k = 0; k < 300; k++) { os_thread([&] { ran++; }, 32 << 20); if (k % 20 == 19) usleep(20000); } usleep(200000); size_t left = ended_threads.size(); check(ran == 300 && left < 40, "300 threads run, and those that ended are cleaned up"); }
        { static size_t got_n; pthread_t t; pthread_create(&t, nullptr, [](void*) -> void* { pthread_attr_t a; pthread_getattr_np(pthread_self(), &a); pthread_attr_getstacksize(&a, &got_n); return nullptr; }, nullptr); pthread_join(t, nullptr); check(got_n >= 1 << 20, "threads without a wish get 1 MB of stack or more"); }
        { HostLock l; long n = 0; std::vector<std::thread> v; for (int k = 0; k < 6; k++) v.emplace_back([&] { for (int j = 0; j < 20000; j++) { std::lock_guard g(l); n++; } }); for (auto& x : v) x.join(); check(n == 120000, "locks between six threads"); }
        { FILE* f = fopen("/tmp/nx_a", "wb"); for (int k = 0; k < 100000; k++) fwrite(&k, 4, 1, f); fclose(f); f = fopen("/tmp/nx_b", "wb"); fputs("old", f); fclose(f); int fd = open("/tmp/nx_a", O_RDONLY); std::atomic<int> wrong{0}; std::vector<std::thread> v;
          for (int k = 0; k < 4; k++) v.emplace_back([&, k] { for (int j = 0; j < 500; j++) { int b[64], at = (j * 7919 + k * 31) % 99000; if (os_read_at(fd, b, 256, at * 4ull) != 256 || b[0] != at || b[63] != at + 63) wrong++; } }); for (auto& x : v) x.join();
          int b[4]; check(!wrong && os_read_at(fd, b, 16, 399992) == 8 && os_read_at(fd, b, 16, 500000) == 0, "reads from four threads, at the end and past it"); close(fd); check(os_replace("/tmp/nx_a", "/tmp/nx_b") && access("/tmp/nx_a", F_OK) && !access("/tmp/nx_b", F_OK), "a file replaces another (saves)"); unlink("/tmp/nx_b"); }
    }
    if (is("sound")) { sound(48000, 2, 16, false, "48000 Hz 16 bit stereo"); sound(44100, 2, 16, false, "44100 Hz 16 bit stereo"); sound(24000, 1, 16, false, "24000 Hz 16 bit mono"); sound(44100, 2, 32, true, "44100 Hz float stereo"); sound(22050, 1, 8, false, "22050 Hz 8 bit mono"); }
    if (!known) return printf("no such part: %s\n", w), 2;
    printf("%s: %d failed\n", w, bad); fflush(stdout); _exit(bad != 0);
}
