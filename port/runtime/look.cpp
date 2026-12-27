// Turns the game's camera by exact angles, for the motion sensor and the mouse.
// Every frame the game works out how far its stick or mouse turns the view (after sensitivity, inversion and its curve) and hands that
// to the camera's "movement": on foot, parachute, car... Each kind of movement is a class; the slot in its table is pointed at move() here,
// which adds our angle to the game's own. So limits, collisions and smoothing stay the game's, and the sticks work at the same time.
#include "rt.h"
#include "plat.h"
#include "window.h"
#include <algorithm>
#include <atomic>
#include <math.h>
#include <mutex>
uint32_t rt_proc(const std::string& name); bool win_steers();

static const uint32_t STATE = 0x11958c4, CAMERAS = 0x11900f8, VIEW = 0x11919f4, WORLD = 0x118fb24;     // the game's: state (3 = in play), camera control, camera, world
static const uint32_t UPDATE_SLOT = 0xeb878c, UPDATE = 0x81c960;                                       // the camera control's work for one frame
static const struct { uint32_t slot, fn; const char* name; } MOVES[] = {                                // the movements that a stick can turn
    {0xeb8208, 0x6b26a0, "parachute"}, {0xeb6424, 0x63d0f0, "free"}, {0xeb8234, 0x652160, "freefall"}, {0xeb6450, 0x5bbd90, "attached"},
    {0xeb87f4, 0x546810, "land"}, {0xeb83bc, 0x6fb940, "sea"}, {0xeb83e8, 0x73e950, "air"}};
static const float RAD = 0.01745329252f;
static const int DOWN = 25;                                                                             // the camera set of a knocked down or dead player
static bool aims(int set) { return set == 26 || set == 3 || set == 5 || set == 6 || set == 67; }         // precision aim, scopes, heavy gun, heavy gun zoomed

static std::mutex m; static double want_x, want_y; static int steps;                                    // what win_look asked for since the last frame
static std::atomic<int> play; static std::atomic<uint64_t> seen; static bool ready;                      // as of the last frame, and when that was
static float turn_x, turn_y, stick_x, stick_y, done_y, lead; static bool taken; static uint64_t looked; static const char* name = "-"; static uint32_t mover;     // this frame's turn, for the game's thread alone
static std::atomic<bool> asked;

// The camera only works while the game is in play, so an old answer means a menu, the map or loading
// Called from the platform's code, so it does not count on the register that holds the game's memory (cpu.h): on the console that held something else there once, and the game ended
static int state() {
#ifdef __aarch64__
    return *(volatile int*)(jc2_mem_at + STATE);
#else
    return ld<int>(STATE);
#endif
}
int win_play() { return ready && state() == 3 && plat_ms() - seen < 300 ? play.load() : PLAY_NO; }
void win_look(float x, float y) {
    if (!isfinite(x) || !isfinite(y) || win_play() == PLAY_NO) return;
    std::lock_guard l(m); want_x += x; want_y += y; steps++;
}
void look_tell() { rt_log("view: play %d", win_play()); asked = true; }                                  // the test command "view"

template <int K> static void move(Cpu& s) {
    uint32_t o = s.ecx, c = ARG(0); float x = ld<float>(c + 0x80), y = ld<float>(c + 0x84); name = MOVES[K].name; mover = o; taken = true;
    // The game swings the view back when the stick has rested for a while (in freefall at once). A turn of ours counts as a touch of the stick for one second. The parachute has no such timer
    if (K && (K == 2 && lead || looked && plat_ms() - looked < 1000) && !ld<uint8_t>(o + 0x35)) sto<float>(o + 0x30, 0), sto<uint8_t>(o + 0x36, 0);
    sto<float>(c + 0x80, x + turn_x / (K ? 1 : 0.83f));                                                    // under a parachute the view turns by less than the camera's angle
    sto<float>(c + 0x84, y + turn_y);
    float before = ld<float>(o + 0xc); jc2_dispatch(s, MOVES[K].fn); if (K < 2) done_y = ld<float>(o + 0xc) - before, stick_y = y; stick_x = x;
    sto<float>(c + 0x80, x); sto<float>(c + 0x84, y);
}
static float height(uint32_t cam) { float f = ld<float>(cam + 0x48); return fabsf(f) < 1 ? -asinf(f) : 0; }     // the angle at which the camera looks up
static void update(Cpu& s) {
    uint32_t o = s.ecx, w = ld<uint32_t>(WORLD), p = w ? ld<uint32_t>(w + 0x3570) : 0, v = ld<uint32_t>(VIEW), cam = v ? ld<uint32_t>(v + 0x10) : 0; uint64_t t = plat_ms();
    int set = ld<int>(o + 0x18); float fov = cam ? ld<float>(cam + 0x618) / RAD : 40;
    bool on = ld<int>(STATE) == 3 && ld<uint8_t>(o + 0xc) && p && set != DOWN;                          // the camera is off in films and while loading
    int now = !on ? PLAY_NO : ld<int>(p + 0x300) || aims(set) ? PLAY_AIM : PLAY_FREE;       // p + 0x300: 1 precision aim, 2 and 3 a scope
    double x, y; int n; { std::lock_guard l(m); x = want_x; y = want_y; n = steps; want_x = want_y = steps = 0; }
    if (!on || t - seen > 300) x = y = 0;                                                               // nothing left over from before a menu or a film
    // A zoomed view turns less, so that things cross the screen as fast as without zoom (on foot the game's view is 40 degrees high)
    static float owed, gain = 1;
    float zoom = fov > 1 && fov < 40 ? tanf(fov / 2 * RAD) / tanf(20 * RAD) : 1;
    turn_x = (float)(-x * zoom * RAD); float ask_y = (float)(y * zoom * RAD) + owed; turn_y = ask_y / gain; taken = false;
    static float lx, ly; float dt = std::min<uint64_t>(t - seen, 100) / 1000.f, fade = exp(-dt * 2); lx = lx * fade + turn_x / RAD; ly = ly * fade + (float)(y * zoom); if ((x || y) && hypotf(lx, ly) > 0.5f) looked = t;   // the trembling of a hand is no touch of the stick
    // In freefall the body turns after the camera, and the camera sits on the body: a view turned by 10 degrees would go on turning, by 40 in all.
    // So the body's turn is taken off the camera's until the body has come to rest behind it, and the view stays where it was turned to.
    // While the player steers, or turns with the stick, only as much is taken off as the body has followed our turn, and the rest is as ever
    static float body, turned; static bool fell; static uint64_t steered, last; if (stick_x || win_steers()) steered = t; if (!fell || !on) lead = 0, last = 0; else if (turn_x) last = t;
    bool hold = last && t - last < 3000 && t - steered > 1000; if (hold && t - last > 500 && !lead && fabsf(turned) < 0.03f * dt) last = 0, hold = false;
    if (fell && (hold || lead || turn_x)) {
        float rest = ld<float>(mover + 8) - lead, back = hold ? turned : lead * turned > 0 ? copysignf(std::min(fabsf(turned), fabsf(lead)), lead) : 0;
        lead += turn_x - back; turn_x -= back; if (t - steered > 1000) turn_x -= rest * (1 - exp(-dt * 4));
    }
    play = now; seen = t;
    float h = cam ? height(cam) : 0; done_y = stick_x = stick_y = 0;
    jc2_dispatch(s, UPDATE);
    // On foot and under a parachute the game bends the way from its angle to the view: 5 degrees more turn the view by 9 near the ground and by 3.5 near the sky.
    // So it is watched how far the view really went, and what is missing or too much is made up for in the next frame
    float went = cam ? height(cam) - h : 0, whole = turn_y + stick_y; owed = 0;
    if (fabsf(done_y) > 0.05f * RAD && !ld<int>(o + 0x20) && went / done_y > 0.4f && went / done_y < 2.5f) {       // o + 0x20: changing from one camera to another
        float r = went / done_y; gain += (r - gain) * std::min(0.5f, fabsf(done_y) / RAD);
        if (fabsf(done_y - whole) < 0.001f) owed = ask_y - turn_y * r;                                  // otherwise the view is at its limit
    }
    fell = taken && MOVES[2].name == name; if (fell && cam) {
        float at = ld<float>(mover + 8), b = remainderf(atan2f(ld<float>(cam + 0x44), ld<float>(cam + 0x4c)) - at, 6.2831853f); turned = remainderf(b - body, 6.2831853f); body = b;
        if (fabsf(turned) > 0.2f) turned = 0;                                                           // a jump, no turn
        lead = lead > 0 ? std::min(lead, std::max(at, 0.f)) : std::max(lead, std::min(at, 0.f)); if (fabsf(lead) < 0.05f * RAD) lead = 0;       // no more than there is within the limits
    } else turned = 0;
    turn_x = turn_y = 0;

    static int was = -1; static uint64_t said, summed; static double ax, ay, lost; static int an;        // the log: changes, and sums while there is something to sum
    if (now != was && t - said > 1000) rt_log("look: %s, camera %d %s", now == PLAY_AIM ? "aiming" : now ? "in play" : "not in play", set, name), was = now, said = t;
    an += n; if (taken) ax += fabs(x) * zoom, ay += fabs(y) * zoom; else lost += fabs(x) + fabs(y);
    if (an && t - summed > 10000) rt_log("look: %d steps turned the view %.1f degrees across and %.1f up or down, %.1f had no effect; camera %d %s, %.0f degrees high", an, ax, ay, lost, set, name, fov), an = 0, ax = ay = lost = 0, summed = t;
    if (asked.exchange(false) && cam) rt_log("view: yaw %.3f pitch %.3f, camera yaw %.3f pitch %.3f, set %d %s, fov %.2f, state %d on %d", -atan2f(ld<float>(cam + 0x44), ld<float>(cam + 0x4c)) / RAD, -asinf(ld<float>(cam + 0x48)) / RAD,
        mover ? -ld<float>(mover + 8) / RAD : 0, mover ? ld<float>(mover + 12) / RAD : 0, set, name, fov, ld<int>(STATE), ld<uint8_t>(o + 0xc));
}
static const Import T[] = {{"look!update", update}, {"look!0", move<0>}, {"look!1", move<1>}, {"look!2", move<2>}, {"look!3", move<3>}, {"look!4", move<4>}, {"look!5", move<5>}, {"look!6", move<6>}};
IMPORTS(T)
// Called once, before the game makes its first camera. Another program than the one this was made for is left alone
void look_start() {
    ready = ld<uint32_t>(UPDATE_SLOT) == UPDATE && ld<uint32_t>(0x5d9d51) == STATE && ld<uint32_t>(0x517917) == CAMERAS; for (auto& x : MOVES) ready &= ld<uint32_t>(x.slot) == x.fn;
    rt_log("look: %s", ready ? "ready" : "unknown program, the camera cannot be turned by motion or mouse"); if (!ready) return;
    int k = 0; for (auto& x : MOVES) sto<uint32_t>(x.slot, rt_proc("look!" + std::to_string(k++))); sto<uint32_t>(UPDATE_SLOT, rt_proc("look!update"));
}
