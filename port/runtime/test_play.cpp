// Test commands that act on the game itself (JC2_CMD, see window.cpp): spawn vehicles, move the player, start and complete missions, send the game's events.
// They run on the game's main thread between two frames, and call the game's own functions; the addresses are those of the one program that is supported.
#include "rt.h"
#include "plat.h"
#include <algorithm>
#include <deque>
#include <math.h>
#include <mutex>
#include <string.h>
#include <vector>

static const uint32_t WORLD = 0x118fb24, STATE = 0x11958c4, VEHICLES = 0x1191918, OBJECTS = 0x1191720, MISSIONS = 0x11919fc, GAME = 0x118fb30, WEAPONS = 0x11917f4, HEAT = 0x1191710, CLOCK = 0x1191154, VIEW = 0x11919f4, EMPTY = 0xe1fe9c;
static std::mutex m; static std::deque<std::string> todo;
bool play_command(const char* line) {                         // from commands() in window.cpp; false: not one of these
    static const char* const names[] = {"event", "time", "remove", "beside", "tp", "warp", "pos", "types", "spawn", "missions", "mission", "objectives", "weapon", "grenades", "money", "heat", "state", "dump", "peek", "poke"};
    char a[32] = ""; sscanf(line, "%31s", a); for (auto n : names) if (!strcmp(a, n)) { std::string l = line; while (l.size() && (uint8_t)l.back() <= 32) l.pop_back(); std::lock_guard g(m); todo.push_back(l); return true; } return false;
}

static uint32_t u(uint32_t a) { return ld<uint32_t>(a); }
static float f(uint32_t a) { return ld<float>(a); }
static uint32_t bits(float v) { uint32_t b; memcpy(&b, &v, 4); return b; }
static uint32_t on(Cpu& s, uint32_t fn, uint32_t self_, std::initializer_list<uint32_t> args = {}) { s.ecx = self_; return rt_call(s, fn, args); }      // a method
static uint32_t slot(Cpu& s, uint32_t o, uint32_t at, std::initializer_list<uint32_t> args = {}) { return on(s, u(u(o) + at), o, args); }                   // a virtual one
static uint32_t zeroed(uint32_t n) { uint32_t p = g_alloc(n); memset(G(p), 0, n); return p; }
static uint32_t strings(int n) { uint32_t p = zeroed(28 * n); for (int k = 0; k < n; k++) sto<uint32_t>(p + 28 * k + 24, 15); return p; }                   // empty std::strings
static std::string sstr(uint32_t p) { return std::string(cs(u(p + 24) > 15 ? u(p + 4) : p + 4), std::min(u(p + 20), 400u)); }
static uint32_t player() { uint32_t w = u(WORLD); return w ? u(w + 0x3570) : 0; }
static uint32_t rico() { uint32_t p = player(); return p ? u(p + 0x48) : 0; }                                                                             // the player's character
static bool in_play() { return u(STATE) == 3 && rico(); }
static const uint32_t MATRIX = 0x15c;                                                                                                                     // of the character
static void event(Cpu& s, const char* name, uint32_t data = 0) { uint32_t n = g_str(name); rt_call(s, 0x4e88b0, {n, EMPTY, data}, true); g_free(n); }

// ---- vehicles ----
struct Made { std::string name; uint32_t v, count; }; static std::vector<Made> made;
struct Wait { std::string name; uint32_t id; float ahead, side, up; uint64_t since; }; static std::deque<Wait> waits;
static uint32_t pool() { return u(VEHICLES) + 0x1720; }
static uint32_t types(int& n) { uint32_t a = u(pool() + 0x28); n = a ? (u(pool() + 0x2c) - a) / 0x28 : 0; return a; }
static uint32_t type_named(const std::string& name) { int n; uint32_t a = types(n); for (int k = 0; k < n; k++) if (sstr(a + 0x28 * k + 12) == name) return a + 0x28 * k; return 0; }
static void ask(Cpu& s, const Wait& w) { uint32_t i = zeroed(4); sto<uint32_t>(i, w.id); on(s, 0x73fdb0, u(VEHICLES), {i, 0}); g_free(i); }                // load its files, most important category
static uint32_t make(Cpu& s, const Wait& w) {                  // as the game makes a parked car (0x537620)
    uint32_t id = zeroed(4), two = zeroed(8), six = strings(6), one = strings(1), mat = zeroed(64), none = zeroed(16); sto<uint32_t>(id, w.id); uint32_t c = rico();
    memcpy(G(mat), G(c + MATRIX), 64); uint32_t cam = u(u(VIEW) + 0x10); float fx = -f(cam + 0x44), fz = -f(cam + 0x4c), l = hypotf(fx, fz); fx /= l; fz /= l;       // ahead: where the camera looks
    float turn[12] = {fz, 0, -fx, 0, 0, 1, 0, 0, fx, 0, fz, 0}; if (w.side) memcpy(turn, (float[12]){fx, 0, fz, 0, 0, 1, 0, 0, -fz, 0, fx, 0}, 48); memcpy(G(mat), turn, 48);      
    sto<float>(mat + 48, f(mat + 48) + fx * w.ahead - fz * w.side); sto<float>(mat + 52, f(mat + 52) + w.up); sto<float>(mat + 56, f(mat + 56) + fz * w.ahead + fx * w.side);
    on(s, 0x84c4c0, u(VEHICLES), {two, 6, six, id, 8, one}); uint32_t v = u(two), count = u(two + 4);
    if (v) {
        sto<uint32_t>(v + 0x4ac, 0); slot(s, v + 4, 0x40, {mat}); slot(s, v + 4, 0xc); slot(s, v + 4, 0x94, {1}); slot(s, v, 0xa8, {none}); on(s, 0x5d7d90, v, {1});
        __atomic_fetch_add((uint32_t*)G(count + 4), 1, __ATOMIC_SEQ_CST); slot(s, u(OBJECTS), 8, {v + 4, count}); made.push_back({w.name, v, count});
    }
    float x = f(mat + 48), y = f(mat + 52), z = f(mat + 56); for (uint32_t p : {id, two, six, one, mat, none}) g_free(p);
    rt_log("play: %s %s at %.1f %.1f %.1f, object %x, after %llu ms", w.name.c_str(), v ? "made" : "could not be made", x, y, z, v, (unsigned long long)(plat_ms() - w.since)); return v;
}
static void vehicles(Cpu& s) {
    for (size_t k = 0; k < waits.size(); k++) {
        Wait w = waits[k]; int state = -2, n = u(pool()); for (int j = 0; j < n; j++) if (uint32_t t = u(pool() + 0x20) + 0x58 * j; u(t + 12) == w.id) state = u(t);
        if (state == 2) { waits.erase(waits.begin() + k--); make(s, w); }
        else if (plat_ms() - w.since > 15000) { rt_log("play: %s was not loaded in time, state %d", w.name.c_str(), state); waits.erase(waits.begin() + k--); }
        else ask(s, w);
    }
}

// ---- weapons, state ----
static uint32_t inventory() { uint32_t r = rico(); return r ? u(r + 0x484) : 0; }
static void weapon(Cpu& s, int at, const char* name) {         // slots: 0 and 1 the hands, 2 the back, 4 a heavy one that is carried
    uint32_t inv = inventory(), two = zeroed(8), one = strings(1), n = g_str(name); if (!inv) return;
    sto<uint32_t>(one + 4, n); sto<uint32_t>(one + 20, strlen(name)); sto<uint32_t>(one + 24, strlen(name) > 15 ? strlen(name) : 16);                    // (never freed by the game: only compared)
    on(s, 0x50eca0, u(WEAPONS), {two, one}); uint32_t w = u(two); if (!w) { rt_log("play: no weapon %s", name); return; }
    slot(s, w + 4, 0xc); on(s, 0x7d60c0, inv, {two, (uint32_t)at}); on(s, 0x567230, w, {on(s, 0x59adf0, w, {0})}); bool ok = on(s, 0x54bce0, rico(), {uint32_t(at == 4 ? 5 : at + 1), 1}) & 255;
    rt_log("play: weapon %s in slot %d, %s, clip %d, rest %d", name, at, ok ? "in hand" : "not taken in hand", u(w + 0x254), u(w + 0x1e8));
}
static void state(Cpu&) {                                      // all a test wants to know, in one line
    uint32_t r = rico(), inv = inventory(); if (!inv) return; std::string t; char b[200];
    for (int k = 0; k < 5; k++) if (uint32_t w = u(inv + 0x3c + 8 * k)) { snprintf(b, sizeof b, " %d:%s %d/%d", k, sstr(u(w + 0x224) + 0x9c).c_str(), u(w + 0x254), u(w + 0x1e8)); t += b; }
    int people = 0, near_ = 0, dead = 0; float x = f(r + MATRIX + 48), z = f(r + MATRIX + 56); uint32_t w = u(WORLD);
    for (uint32_t p = u(w + 0x10); p < u(w + 0x14); p += 4) { uint32_t c = u(p) - 0xf0; if (c == r) continue; people++; if (hypotf(f(c + MATRIX + 48) - x, f(c + MATRIX + 56) - z) < 60) { near_++; if (f(c + 0xe8) <= 0) dead++; } }
    uint32_t p = player(); rt_log("play: state: health %.0f, at %.0f %.0f %.0f, heat %.1f, money %d, chaos %d, people %d (near %d, dead %d), grenades %d %d, active slot %d;%s", f(r + 0xe8), x, f(r + MATRIX + 52), z, f(u(HEAT) + 0x30), u(p + 0x3d0), u(p + 0x3d4), people, near_, dead, u(inv + 0xd4), u(inv + 0xd8), u(inv + 0x64), t.c_str());
}
static uint32_t mission_named(const char* n) { uint32_t g = u(MISSIONS); for (uint32_t p = u(g + 0x28); p && p < u(g + 0x2c); p += 4) if (!strcmp(cs(u(p) + 0xbc), n)) return u(p); return 0; }

// ---- commands ----
static void run(Cpu& s, const std::string& line) {
    char a[32] = "", b[128] = ""; float x = 0, y = 0, z = 0; int n = sscanf(line.c_str(), "%31s %127s %f %f %f", a, b, &x, &y, &z); std::string c = a;
    if (c == "event") { uint32_t d = 0; if (n > 2) d = zeroed(16), sto<int>(d, (int)x); event(s, b, d); if (d) g_free(d); }
    else if (c == "time") { sto<float>(u(CLOCK) + 0x20, atof(b)); on(s, 0x903ae0, u(CLOCK)); }
    else if (c == "remove") { for (; !made.empty(); made.pop_back()) slot(s, u(OBJECTS), 12, {made.back().v + 4, made.back().count}); }
    else if (c == "beside" && !made.empty()) {                  // beside [side] [up]: puts the player next to the last vehicle made, facing it
        uint32_t v = made.back().v, mat = zeroed(64); slot(s, v + 4, 0x48, {mat}); float side = n > 1 ? atof(b) : -2.5f, up = n > 2 ? x : 0.3f, rx = f(mat), rz = f(mat + 8), k = side > 0 ? 1 : -1;
        rt_log("play: %s is at %.1f %.1f %.1f, up %.2f", made.back().name.c_str(), f(mat + 48), f(mat + 52), f(mat + 56), f(mat + 20));
        float t[16] = {-rz * k, 0, rx * k, 0, 0, 1, 0, 0, rx * k, 0, rz * k, 0, f(mat + 48) + rx * side, f(mat + 52) + up, f(mat + 56) + rz * side, 1}; memcpy(G(mat), t, 64); slot(s, u(WORLD), 0x20, {mat, 0, 0, 0}); g_free(mat);
    }
    else if (c == "pos") { if (uint32_t r = rico()) rt_log("play: player at %.1f %.1f %.1f, health %.2f, state %d", f(r + MATRIX + 48), f(r + MATRIX + 52), f(r + MATRIX + 56), f(r + 0xe8), u(STATE)); }
    else if (c == "tp" || c == "warp") {                       // tp x y z: at once. warp x y z: with a loading screen, for far places (as 0x727fc0)
        uint32_t r = rico(); if (!r) return; uint32_t mat = zeroed(64); memcpy(G(mat), G(r + MATRIX), 64); float tx = atof(b); sto<float>(mat + 48, tx); sto<float>(mat + 52, x); sto<float>(mat + 56, y);
        if (c == "tp") slot(s, u(WORLD), 0x20, {mat, 0, 0, 0});
        else {
            uint32_t g = u(GAME), q = zeroed(32), k = zeroed(4); event(s, "gui.loadingscreen.show"); sto<uint32_t>(0x105f754, 5); sto<uint8_t>(g + 0x15, 1); sto<uint8_t>(g + 0x3e9, 1);
            slot(s, u(WORLD), 0x20, {mat, 0, 0, 1}); on(s, 0x6a9560, g + 0x24, {q}); on(s, 0x81a1a0, q); for (int v : {0x19, 0x1a, 0x1b, 0x1e}) sto<uint8_t>(k, v), on(s, 0x634950, g + 0x24, {k}); g_free(q); g_free(k);
        }
        g_free(mat);
    }
    else if (c == "types") { int k; uint32_t t = types(k); for (int j = 0; j < k; j++, t += 0x28) rt_log("play: type %d %08x %s (%d %d %d)", j, u(t), sstr(t + 12).c_str(), ld<uint16_t>(t + 4), ld<uint16_t>(t + 6), ld<uint16_t>(t + 8)); }
    else if (c == "spawn") { uint32_t t = type_named(b); if (!t) rt_log("play: no vehicle type %s", b); else waits.push_back({b, u(t), n > 2 ? x : 7, n > 3 ? y : 0, n > 4 ? z : 1, plat_ms()}); }
    else if (c == "missions") {
        uint32_t g = u(MISSIONS); if (!g) return; rt_log("play: current mission %x", u(g + 0xd8));
        for (uint32_t p = u(g + 0x28); p && p < u(g + 0x2c); p += 4) { uint32_t o = u(p), k = u(o + 0xec); if ((k < 3 || k > 6) && k != 18) continue; rt_log("play: mission %s kind %d, valid %d active %d done %d, loaded %d", cs(o + 0xbc), u(o + 0xec), ld<uint8_t>(o + 0xe0), ld<uint8_t>(o + 0xe1), ld<uint8_t>(o + 0xe2), ld<uint8_t>(o + 0x95)); }
    }
    else if (c == "mission") {                                  // mission NAME [start | WHAT]: sends msy.NAME.WHAT, tells the mission's state before it
        uint32_t o = mission_named(b); if (!o) { rt_log("play: no mission %s", b); return; } char w[64] = ""; sscanf(line.c_str(), "%*s %*s %63s", w);
        rt_log("play: mission %s kind %d, valid %d active %d done %d, loaded %d%s%s", b, u(o + 0xec), ld<uint8_t>(o + 0xe0), ld<uint8_t>(o + 0xe1), ld<uint8_t>(o + 0xe2), ld<uint8_t>(o + 0x95), *w ? ", now " : "", w); if (!strcmp(w, "start")) on(s, 0x705e90, o, {1}), slot(s, o, 0x18); else if (*w) event(s, ("msy." + std::string(b) + "." + w).c_str());
    }
    else if (c == "objectives") {                               // objectives NAME [next]: lists them; next: completes the ones that are active
        uint32_t o = mission_named(b); if (!o) { rt_log("play: no mission %s", b); return; } bool next = strstr(line.c_str(), " next"); std::vector<std::string> go;
        for (uint32_t p = u(o + 0xb0); p && p < u(o + 0xb4); p += 4) { uint32_t j = u(p); std::string nm = cs(j + 8); int act = ld<uint8_t>(j + 0x20), done = ld<uint8_t>(j + 0x21); rt_log("play: %s objective %s active %d completed %d", b, nm.c_str(), act, done); if (next && act && !done) go.push_back(nm); }
        for (auto& nm : go) rt_log("play: completing %s", nm.c_str()), event(s, ("msy." + nm + ".complete").c_str());
    }
    else if (c == "weapon") { const char* p = line.c_str() + 6; while (*p == ' ') p++; int at = atoi(p); while (*p && *p != ' ') p++; while (*p == ' ') p++; weapon(s, at, p); }
    else if (c == "grenades") { if (uint32_t inv = inventory()) on(s, 0x6fd3e0, inv, {(uint32_t)atoi(b), (uint32_t)x}), on(s, 0x8473a0, inv, {(uint32_t)atoi(b)}); }       // grenades KIND NUMBER; 0 grenades, 1 explosives with a trigger
    else if (c == "money") { if (uint32_t p = player()) sto<uint32_t>(p + 0x3d0, atoi(b)); }
    else if (c == "heat") { if (uint32_t h = u(HEAT)) sto<float>(h + 0x30, atof(b)); }
    else if (c == "state") state(s);
    else if (c == "dump") { if (FILE* o = fopen((rt_user + "/memory.bin").c_str(), "wb")) { static const uint32_t top = 0x7ff00000; uint32_t hi = u(0x10000000 - 4); (void)hi; fseeko64(o, 0x10000, SEEK_SET); uint32_t end = g_alloc(16); fwrite(G(0x10000), 1, std::min(end, top) - 0x10000, o); fclose(o); rt_log("play: memory saved"); } }
    else if (c == "peek") { uint32_t p = strtoul(b, 0, 16); rt_log("play: %08x: %08x %08x %08x %08x", p, u(p), u(p + 4), u(p + 8), u(p + 12)); }
    else if (c == "poke") { char v[32] = "0"; sscanf(line.c_str(), "%*s %*s %31s", v); sto<uint32_t>(strtoul(b, 0, 16), strtoul(v, 0, 16)); }
}
void play_tick(Cpu& s) {                                       // once a frame, from PeekMessage
    static const bool any = getenv("JC2_CMD"); if (!any) return; static bool busy; if (busy) return;
    std::deque<std::string> now; { std::lock_guard l(m); now.swap(todo); } if (now.empty() && waits.empty()) return;
    busy = true; Cpu keep = s; for (auto& l : now) run(s, l); if (in_play()) vehicles(s); uint32_t sp = s.esp; s = keep; if (sp != keep.esp) rt_log("play: the stack moved"); busy = false;
}
