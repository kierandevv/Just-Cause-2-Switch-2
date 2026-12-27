// Changes the game's graphics options while it runs, when the console is docked or taken out of the dock.
// It is done the way the game's own menu does it, on the game's own thread and between two frames: the options go to its settings, which it
// looks through each frame, and edge smoothing, size and v-sync are asked of its renderer, which rebuilds its pictures after the frame.
// The settings file keeps what the player chose in the menu, never what jc2.ini says: jc2.ini may name an option for one mode only.
#include "rt.h"
#include "plat.h"
#include "window.h"
#include "dock.h"
#include <algorithm>
#include <chrono>
#include <string.h>
uint32_t rt_proc(const std::string& name);

static const uint32_t SETTINGS = 0x1196074, RENDERER = 0x118fbdc, STATE = 0x11958c4, VALUES = 0x8c, SET = 0x5b5530;       // the game's: settings, renderer, state (2 = loading), where the values begin, set(number, value)
static const uint32_t SAMPLES = 0x13d9abc, VSYNC = 0x13d9ab8, WIDTH = 0x13d9aac, HEIGHT = 0x13d9ab0;                    // of the pictures there are now
static const uint32_t SAVE_SLOT = 0xeb5904, SAVE = 0x65fdb0, LOAD_SLOT = 0xeb598c, LOAD = 0x54d9c0;
static const uint32_t SIZE_1 = 0x1e, SIZE_4 = 0x21, MSAA = 0x22, VSYNC_ = 0x24;
static const struct { const char* name; uint32_t no; } OPTIONS[] = {{"/aniso=", 0x16}, {"/lodfactor=", 0x17}, {"/shadows=", 0x18}, {"/posteffects=", 0x19}, {"/decals=", 0x1b}, {"/shadowres=", 0x2a}, {"/ssao=", 0x2b},
    {"/plspec=", 0x2c}, {"/edgefade=", 0x2e}, {"/filmgrain=", 0x34}, {"/hbao=", 0x35}, {"/msaa=", MSAA}, {"/vsync=", VSYNC_}};

static bool ready, both[64];                                    // both: jc2.ini names the option for at least one mode
static uint32_t own[64], given[64], before[64];                 // the player's choice; what was last set for the mode; what was set before that, while the change is under way
static std::string now; static bool sized;

static uint32_t at(uint32_t no) { return ld<uint32_t>(SETTINGS) + VALUES + 4 * no; }
static bool find(const std::string& a, const char* k, uint32_t& v) { size_t p = a.find(k); if (p == std::string::npos) return false; v = atoi(a.c_str() + p + strlen(k)); return true; }
static uint32_t wanted(const std::string& a, const char* k, uint32_t no) { uint32_t v; return find(a, k, v) ? v : own[no]; }
static void look() {                                            // what differs from what was set is what the player has chosen since
    for (auto& o : OPTIONS) if (both[o.no]) { uint32_t v = ld<uint32_t>(at(o.no)); if (v == given[o.no]) before[o.no] = v; else if (v != before[o.no]) own[o.no] = given[o.no] = before[o.no] = v; }
}
static void set(Cpu& s, uint32_t no, uint32_t v) { if (ld<uint32_t>(at(no)) != v) s.ecx = ld<uint32_t>(SETTINGS), rt_call(s, SET, {no, v}); }

static void save(Cpu& s) {                                      // instead of CSaveManager::SaveSettings: with the player's choices for a moment
    look(); uint32_t was[64];
    for (uint32_t k = 0; k < 64; k++) if (both[k]) was[k] = ld<uint32_t>(at(k)), sto<uint32_t>(at(k), own[k]);
    jc2_dispatch(s, SAVE);
    for (uint32_t k = 0; k < 64; k++) if (both[k]) sto<uint32_t>(at(k), was[k]);
}
static void load(Cpu& s) {                                      // instead of CSaveManager::LoadSettings: what is there afterwards are the player's choices, read or as before, and the mode's options go on top of them
    look(); uint32_t was[64]; for (uint32_t k = 0; k < 64; k++) if (both[k]) was[k] = ld<uint32_t>(at(k)), sto<uint32_t>(at(k), own[k]);
    jc2_dispatch(s, LOAD);
    for (uint32_t k = 0; k < 64; k++) if (both[k]) own[k] = ld<uint32_t>(at(k));
    for (auto& o : OPTIONS) if (both[o.no] && o.no != MSAA && o.no != VSYNC_) set(s, o.no, wanted(now, o.name, o.no)), given[o.no] = before[o.no] = ld<uint32_t>(at(o.no)), was[o.no] = given[o.no];
    for (uint32_t k = 0; k < 64; k++) if (both[k]) sto<uint32_t>(at(k), was[k]);      // samples, size and v-sync: as the renderer has them
    rt_log("settings loaded");
}
void dock_args(uint32_t from) {                                 // the game turns its options into numbers: just before the first one its settings are as they were in the file
    if (ready || from < 0x42d7e5 || from > 0x42f000) return;
    std::string a = dock_options(0), b = dock_options(1); if (a.empty() && b.empty()) return;
    if (ld<uint32_t>(SAVE_SLOT) != SAVE || ld<uint32_t>(LOAD_SLOT) != LOAD || !ld<uint32_t>(SETTINGS)) return;
    ready = true; uint32_t v; now = dock_now();
    for (uint32_t k = 0; k < 0x36; k++) own[k] = ld<uint32_t>(at(k));
    for (auto& o : OPTIONS) both[o.no] = find(a, o.name, v) || find(b, o.name, v), given[o.no] = before[o.no] = wanted(now, o.name, o.no);
    sized = find(a, "/width=", v) || find(b, "/width=", v); for (uint32_t k = SIZE_1; k <= SIZE_4; k++) both[k] = sized;
    sto<uint32_t>(SAVE_SLOT, rt_proc("dock!save")); sto<uint32_t>(LOAD_SLOT, rt_proc("dock!load"));
}

void dock_tell() {                                              // the test command "options"
    std::string t; for (auto& o : OPTIONS) t += std::string(o.name + 1) + std::to_string(ld<int>(at(o.no))) + (both[o.no] ? "(own " + std::to_string((int)own[o.no]) + ") " : " ");
    uint32_t r = ld<uint32_t>(RENDERER);
    rt_log("options: %s| drawn at %ux%u, %u samples, v-sync %u; state %d, renderer %d", t.c_str(), ld<uint32_t>(WIDTH), ld<uint32_t>(HEIGHT), ld<uint32_t>(SAMPLES), ld<uint32_t>(VSYNC), ld<int>(STATE), r ? ld<int>(r + 0x1450) : -1);
}

static bool said; static std::chrono::steady_clock::time_point since, last; static int watch; static double longest;     // watch: frames still to be timed after a change
void dock_step(Cpu& s) {                                        // from the game's own thread, when it has worked off its window's messages: between two frames
    if (ready) for (uint32_t no : {MSAA, VSYNC_}) if (uint32_t v = ld<uint32_t>(at(no)); v == given[no]) before[no] = v;     // the renderer's change has arrived in the settings
    auto t = std::chrono::steady_clock::now();
    if (watch) { longest = std::max(longest, std::chrono::duration<double, std::milli>(t - last).count()); if (!--watch) rt_log("the longest frame of the change took %.1f ms", longest); }
    last = t;
    if (!dock_waits()) return;
    uint32_t r = ld<uint32_t>(RENDERER); if (!said) said = true, since = t;
    // A loading screen or a file being written is waited for, and so is a change that is under way
    if (!ready || !r || ld<int>(r + 0x1450) != 1 || ld<int>(STATE) == 2 || rt_writing) return;
    int w, h; std::string a = dock_take(w, h); said = false; look(); now = a;
    for (auto& o : OPTIONS) if (both[o.no] && o.no != MSAA && o.no != VSYNC_) { uint32_t v = wanted(a, o.name, o.no); set(s, o.no, v); given[o.no] = before[o.no] = ld<uint32_t>(at(o.no)); if (given[o.no] != v) rt_log("the game takes no %s%u", o.name + 1, v); }
    uint32_t samples = both[MSAA] ? std::max(1u, wanted(a, "/msaa=", MSAA)) : ld<uint32_t>(SAMPLES), vsync = both[VSYNC_] ? wanted(a, "/vsync=", VSYNC_) != 0 : ld<uint32_t>(VSYNC) != 0; bool all = samples != ld<uint32_t>(SAMPLES) || vsync != (ld<uint32_t>(VSYNC) != 0);
    if (all) {
        if (!w) w = ld<int>(WIDTH), h = ld<int>(HEIGHT);
        before[MSAA] = ld<uint32_t>(at(MSAA)); before[VSYNC_] = ld<uint32_t>(at(VSYNC_)); given[MSAA] = samples; given[VSYNC_] = vsync;
        sto<uint8_t>(r + 0x146d, 0);                            // an earlier size that has not been taken yet
        s.ecx = r; rt_call(s, ld<uint32_t>(ld<uint32_t>(r) + 0x18), {(uint32_t)w, (uint32_t)h, samples, ~0u, ~0u, vsync, 0});
    } else if (w) win_message(5, 0, w | h << 16);
    rt_log("options changed after %.0f ms: %s; drawing at %dx%d with %u samples%s", std::chrono::duration<double, std::milli>(t - since).count(), a.c_str(), w, h, samples, all ? "" : " as before");
    watch = 20; longest = 0;
}
static const Import T[] = {{"dock!save", save}, {"dock!load", load}};
IMPORTS(T)
