#include "window.h"
#include "rt.h"
#include "d3d10.h"
#include "plat.h"
#include "dock.h"
#include <algorithm>
#include <chrono>
#include <deque>
#include <vector>
#include <utility>
#include <string.h>
#include <mutex>
static std::mutex m; static std::deque<WinMsg> q; static InputState in;
struct DiEvent { uint32_t at, value, time, no; }; static std::deque<DiEvent> evs[2];        // DirectInput's buffered events: mouse, keyboard
static void event(int dev, uint32_t at, uint32_t v) { static uint32_t no; static const auto t0 = std::chrono::steady_clock::now(); evs[dev].push_back({at, v, (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(), ++no}); if (evs[dev].size() > 256) evs[dev].pop_front(); }
static void set_key(uint8_t k, bool on) { if (k && !in.key[k] == on) in.key[k] = on ? 0x80 : 0, event(1, k, in.key[k]); }
static void set_button(int b, bool on) { in.button[b & 7] = on ? 0x80 : 0; event(0, 12 + (b & 7), in.button[b & 7]); }
static void move(int x, int y, int z) { in.mx += x; in.my += y; in.wheel += z; if (x) event(0, 0, x); if (y) event(0, 4, y); if (z) event(0, 8, z); }
static Pad pad; static bool pad_on;
void win_message(uint32_t msg, uint32_t w, uint32_t l) { std::lock_guard g(m); q.push_back({msg, w, l}); }
void win_key(uint8_t k, bool on) { std::lock_guard l(m); set_key(k, on); }
void win_button(int b, bool on) { std::lock_guard l(m); set_button(b, on); }
void win_move(int x, int y, int z) { std::lock_guard l(m); move(x, y, z); }
void win_release() { std::lock_guard l(m); for (int k = 0; k < 256; k++) if (in.key[k]) set_key(k, false); for (int k = 0; k < 8; k++) if (in.button[k]) set_button(k, false); }
void win_pad(const Pad& p, bool present) { std::lock_guard l(m); pad = p; pad_on = present; }
bool win_steers() { std::lock_guard l(m); return abs(pad.lx) > 8000; }                                    // for look.cpp: the left stick is pushed sideways
bool win_create(const char* title, uint32_t w, uint32_t h) {
    if (!plat_open(title, w, h, getenv("JC2_HIDDEN"))) return rt_log("no window: %s", plat_error()), false;
    std::lock_guard l(m); for (WinMsg x : {WinMsg{0x1c, 1, 0}, {6, 1, 0}, {7, 0, 0}}) q.push_back(x);                     // WM_ACTIVATEAPP, WM_ACTIVATE, WM_SETFOCUS
    return true;
}
static const struct { const char* name; uint16_t bit; } PAD[] = {{"up", 1}, {"down", 2}, {"left", 4}, {"right", 8}, {"start", 16}, {"back", 32}, {"ls", 64}, {"rs", 128}, {"lb", 256}, {"rb", 512}, {"a", 0x1000}, {"b", 0x2000}, {"x", 0x4000}, {"y", 0x8000}};
static std::string shot_name; void look_start(); void parachute_start(); void look_tell(); bool test_line(const char* line); void test_run(); bool play_command(const char* line); void play_tick(Cpu& s);      // test_dlc.cpp, test_play.cpp
// Test runs are driven through a file, JC2_CMD, that is read as it grows: "key return 100", "pad a 100", "stick l 1 0 500", "trigger r 1 500" (times in ms), "mouse 10 0", "shot name", "size 1920 1080", "look 10 -5" (degrees right and up), "view" (logs the camera's angles), "dock 1" (as if the console were docked, 0: undocked), "options" (logs the graphics options), "quit"
static void commands() {
    static FILE* f = getenv("JC2_CMD") ? fopen(getenv("JC2_CMD"), "r") : nullptr; static std::vector<std::pair<uint64_t, std::string>> ends; if (!f) return;
    auto set = [](const std::string& a, const std::string& b, float x, float y, bool on) {
        if (a == "key") { if (uint8_t k = plat_key(b.c_str())) set_key(k, on); else rt_log("no key named %s", b.c_str()); }
        else if (a == "button") set_button(atoi(b.c_str()), on);
        else pad_on = true;
        if (a == "pad") for (auto& p : PAD) if (b == p.name) pad.buttons = on ? pad.buttons | p.bit : pad.buttons & ~p.bit;
        if (a == "stick") { int16_t v = on ? (int16_t)(x * 32767) : 0, w = on ? (int16_t)(y * 32767) : 0; if (b == "l") pad.lx = v, pad.ly = w; else pad.rx = v, pad.ry = w; }
        if (a == "trigger") (b == "l" ? pad.lt : pad.rt) = on ? (uint8_t)(x * 255) : 0;
    };
    uint64_t t = plat_ms(); std::lock_guard l(m);
    for (size_t k = 0; k < ends.size();) if (ends[k].first <= t) { char a[32], b[64]; sscanf(ends[k].second.c_str(), "%31s %63s", a, b); set(a, b, 0, 0, false); ends.erase(ends.begin() + k); } else k++;
    char line[256]; clearerr(f);
    while (fgets(line, sizeof line, f)) {
        char a[32] = "", b[64] = ""; float x = 100, y = 0, ms = 0; int n = sscanf(line, "%31s %63s %f %f %f", a, b, &x, &y, &ms); std::string c = a; if (n < 1) continue;
        rt_log("command: %.*s", (int)strcspn(line, "\r\n"), line);
        if (test_line(line)) ; else if (c == "quit") q.push_back({0x10, 0, 0}); else if (c == "shot") shot_name = b; else if (c == "size") q.push_back({5, 0, (uint32_t)atoi(b) | (uint32_t)x << 16}); else if (c == "mouse") move(atoi(b), (int)x, 0); else if (c == "look") win_look(atof(b), n > 2 ? x : 0); else if (c == "view") look_tell(); else if (c == "dock") rt_docked(atoi(b)); else if (c == "options") dock_tell(); else if (play_command(line)) continue;
        else { set(c, b, x, y, true); ends.push_back({t + (uint64_t)(c == "stick" ? ms : c == "trigger" ? y : x), c + " " + b}); }
    }
}
std::string win_shot() { std::lock_guard l(m); return std::exchange(shot_name, {}); }
static void pump() { commands(); test_run(); plat_pump(); }
bool win_poll(WinMsg& o, bool remove) { pump(); std::lock_guard l(m); if (q.empty()) return false; o = q.front(); if (remove) q.pop_front(); return true; }
void win_keys(uint8_t key[256]) { std::lock_guard l(m); memcpy(key, in.key, 256); }
void win_mouse(InputState& s) { std::lock_guard l(m); s = in; in.mx = in.my = in.wheel = 0; }

// ---- user32 ----
#define F(n) static void n(Cpu& s)
static uint32_t wndproc; static const uint32_t HWND_ = 0x10001;
F(RegisterClassExA) { wndproc = ld<uint32_t>(ARG(0) + 8); RET(1, 0xc001); }
F(CreateWindowExA) {
    rt_log("window '%s' %dx%d", ARG(2) ? cs(ARG(2)) : "", (int)ARG(6), (int)ARG(7)); win_create(ARG(2) ? cs(ARG(2)) : "", rt_width, rt_height);
    look_start(); parachute_start(); uint32_t c = g_alloc(48); memset(G(c), 0, 48); sto<uint32_t>(c, ARG(11)); if (wndproc) rt_call(s, wndproc, {HWND_, 1, 0, c}); g_free(c); RET(12, HWND_);
}
F(PostMessageA) { win_message(ARG(1), ARG(2), ARG(3)); RET(4, 1); }
F(SendMessageA) { uint32_t r = wndproc ? rt_call(s, wndproc, {HWND_, ARG(1), ARG(2), ARG(3)}) : 0; RET(4, r); }
F(PeekMessageA) { play_tick(s); WinMsg o; if (!win_poll(o, ARG(4) & 1)) { dock_step(s); RET(5, 0); } uint32_t p = ARG(0), v[7] = {HWND_, o.msg, o.w, o.l, 0, 0, 0}; memcpy(G(p), v, 28); RET(5, 1); }
F(DispatchMessageA) { uint32_t p = ARG(0), r = wndproc ? rt_call(s, wndproc, {ld<uint32_t>(p), ld<uint32_t>(p + 4), ld<uint32_t>(p + 8), ld<uint32_t>(p + 12)}) : 0; RET(1, r); }

// ---- DirectInput: a system keyboard and mouse; no joysticks (pads go through XInput) ----
uint32_t rt_proc(const std::string& name);
static uint32_t com(const char* name, int slots, int extra) {
    uint32_t v = g_alloc(4 * slots), o = g_alloc(16); for (int k = 0; k < slots; k++) sto<uint32_t>(v + 4 * k, rt_proc(std::string("dinput8!") + name + "." + std::to_string(k)));
    sto<uint32_t>(o, v); sto<uint32_t>(o + 4, extra); return o;
}
template <int N, uint32_t V> static void ret(Cpu& s) { RET(N, V); }
F(DirectInput8Create) { static uint32_t o = com("Main", 11, 0); sto<uint32_t>(ARG(3), o); RET(5, 0); }
F(CreateDevice) {                                               // GUID_SysMouse 6f1d2b60, GUID_SysKeyboard 6f1d2b61
    static uint32_t key = com("Device", 32, 1), mouse = com("Device", 32, 0); uint32_t g = ld<uint32_t>(ARG(1));
    bool ok = g == 0x6f1d2b60 || g == 0x6f1d2b61; if (!ok) rt_log("dinput: no device %08x", g);
    sto<uint32_t>(ARG(2), ok ? g & 1 ? key : mouse : 0); RET(4, ok ? 0 : 0x80040154);
}
F(GetDeviceState) {
    uint32_t n = ARG(1), p = ARG(2); memset(G(p), 0, n);
    if (ld<uint32_t>(ARG(0) + 4)) { uint8_t k[256]; win_keys(k); memcpy(G(p), k, std::min(n, 256u)); }
    else { InputState i; win_mouse(i); uint8_t b[20]; memcpy(b, &i.mx, 12); memcpy(b + 12, i.button, 8); memcpy(G(p), b, std::min(n, 20u)); }
    RET(3, 0);
}
F(GetDeviceData) {
    auto& q = evs[ld<uint32_t>(ARG(0) + 4)]; uint32_t size = ARG(1), p = ARG(2), n = std::min<uint32_t>(ld<uint32_t>(ARG(3)), q.size()); std::lock_guard l(m);
    if (p) for (uint32_t k = 0; k < n; k++) { memset(G(p + k * size), 0, size); memcpy(G(p + k * size), &q[k], 16); }
    if (!(ARG(4) & 1)) q.erase(q.begin(), q.begin() + n); sto<uint32_t>(ARG(3), n); RET(5, 0);
}
F(EnumDevices) {                                                // (type, callback, its argument, flags)
    for (uint32_t k = 0; k < 2; k++) {
        uint32_t want = ARG(1), type = 0x12 + k; if (want && want != type && want != 2 + k) continue;
        uint32_t p = g_alloc(0x244), g[4] = {0x6f1d2b60 + k, 0x11cfd5a0, 0x4544c7bf, 0x00005453}; memset(G(p), 0, 0x244); sto<uint32_t>(p, 0x244); memcpy(G(p + 4), g, 16); memcpy(G(p + 20), g, 16); sto<uint32_t>(p + 36, type | (k ? 0x400 : 0x200));
        strcpy(cs(p + 40), k ? "Keyboard" : "Mouse"); strcpy(cs(p + 300), k ? "Keyboard" : "Mouse"); uint32_t r = rt_call(s, ARG(2), {p, ARG(3)}); g_free(p); if (!r) break;
    }
    RET(5, 0);
}
F(EnumObjects) {                                                // (callback, its argument, kinds)
    bool key = ld<uint32_t>(ARG(0) + 4); uint32_t cb = ARG(1), arg = ARG(2), kinds = ARG(3) & 0xff;
    auto one = [&](uint32_t guid, uint32_t at, uint32_t type, uint32_t no, const std::string& name) {
        if (kinds && !(kinds & type)) return true; uint32_t p = g_alloc(316); memset(G(p), 0, 316); uint32_t g[4] = {guid, key ? 0x11cfd33cu : 0x11cfc9f3u, 0x4544c7bf, 0x00005453}; sto<uint32_t>(p, 316); memcpy(G(p + 4), g, 16);
        sto<uint32_t>(p + 20, at); sto<uint32_t>(p + 24, type | no << 8); snprintf(cs(p + 32), 260, "%s", name.c_str()); uint32_t r = rt_call(s, cb, {p, arg}); g_free(p); return r != 0;
    };
    if (key) { for (uint32_t d = 1; d < 256; d++) if (std::string n = plat_key_name(d); !n.empty() && !one(0x55728220, d, 4, d, n)) break; }
    else { static const char* A[] = {"X-axis", "Y-axis", "Wheel"}; bool go = true; for (uint32_t k = 0; k < 3 && go; k++) go = one(0xa36d02e0 + k, 4 * k, 1, k, A[k]); for (uint32_t k = 0; k < 5 && go; k++) go = one(0xa36d02f0, 12 + k, 4, 3 + k, "Button " + std::to_string(k)); }
    RET(4, 0);
}
F(GetProperty) { uint32_t p = ARG(2), id = ARG(1); if (id == 4) sto<uint32_t>(p + 16, 0x80000000), sto<uint32_t>(p + 20, 0x7fffffff); else sto<uint32_t>(p + 16, id == 3 ? ld<uint32_t>(p + 8) == 8 ? 120 : 1 : 0); RET(3, 0); }
F(GetCapabilities) { uint32_t p = ARG(1), n = ld<uint32_t>(p), k = ld<uint32_t>(ARG(0) + 4); memset(G(p + 4), 0, n - 4); sto<uint32_t>(p + 4, 1); sto<uint32_t>(p + 8, k ? 0x13 : 0x12); sto<uint32_t>(p + 12, k ? 0 : 3); sto<uint32_t>(p + 16, k ? 256 : 5); RET(2, 0); }
// ---- XInput: the first pad ----
F(XInputGetState) {
    if (ARG(0) || !pad_on) RET(2, 1167); static Pad last; static uint32_t packet; std::lock_guard l(m);
    if (memcmp(&last, &pad, sizeof pad)) last = pad, packet++; sto<uint32_t>(ARG(1), packet); memcpy(G(ARG(1) + 4), &pad, 12); RET(2, 0);
}
F(XInputSetState) {
    if (ARG(0) || !pad_on) RET(2, 1167);
    static uint32_t last; uint32_t v = ld<uint32_t>(ARG(1)); if (v != last) plat_rumble(v & 0xffff, v >> 16); last = v;
    RET(2, 0);
}
static const Import T[] = {
    {"xinput1_3!#2", XInputGetState}, {"xinput1_3!#3", XInputSetState},
#define U(n) {"user32!" #n, n}
    U(RegisterClassExA), U(CreateWindowExA), U(PeekMessageA), U(PostMessageA), U(SendMessageA), U(DispatchMessageA), {"dinput8!DirectInput8Create", DirectInput8Create},
#define I(o, k, ...) {"dinput8!" #o "." #k, __VA_ARGS__}
    I(Main, 1, ret<1, 2>), I(Main, 2, ret<1, 1>), I(Main, 3, CreateDevice), I(Main, 4, EnumDevices), I(Main, 5, ret<2, 0>), I(Main, 7, ret<3, 0>),
    I(Device, 1, ret<1, 2>), I(Device, 2, ret<1, 1>), I(Device, 3, GetCapabilities), I(Device, 4, EnumObjects), I(Device, 19, ret<4, 0>), I(Device, 21, ret<2, 0x80004001>), I(Device, 22, ret<2, 0x80004001>), I(Device, 5, GetProperty), I(Device, 6, ret<3, 0>), I(Device, 7, ret<1, 0>), I(Device, 8, ret<1, 0>), I(Device, 9, GetDeviceState), I(Device, 10, GetDeviceData), I(Device, 11, ret<2, 0>), I(Device, 12, ret<2, 0>), I(Device, 13, ret<3, 0>), I(Device, 25, ret<1, 0>),
};
IMPORTS(T)
