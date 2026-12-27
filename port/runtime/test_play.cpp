// Test commands that act on the game itself (JC2_CMD, see window.cpp): spawn vehicles, move the player, start and complete missions, send the game's events.
// They run on the game's main thread between two frames, and call the game's own functions; the addresses are those of the one program that is supported.
#include "rt.h"
#include "plat.h"
#include <algorithm>
#include <array>
#include <algorithm>
#include <deque>
#include <math.h>
#include <mutex>
#include <string.h>
#include <vector>

static const uint32_t WORLD = 0x118fb24, STATE = 0x11958c4, VEHICLES = 0x1191918, OBJECTS = 0x1191720, MISSIONS = 0x11919fc, ICONS = 0x1190c6c, GAME = 0x118fb30, WEAPONS = 0x11917f4, HEAT = 0x1191710, CLOCK = 0x1191154, VIEW = 0x11919f4, EMPTY = 0xe1fe9c;
static std::mutex m; static std::deque<std::string> todo;
bool play_command(const char* line) {                         // from commands() in window.cpp; false: not one of these
    static const char* const names[] = {"event", "time", "remove", "launch", "beside", "tp", "warp", "pos", "types", "spawn", "tour", "missions", "mission", "quest", "race", "guns", "icons", "objectives", "weapon", "fight", "grenades", "money", "heat", "state", "dump", "peek", "poke"};
    char a[32] = ""; sscanf(line, "%31s", a); for (auto n : names) if (!strcmp(a, n)) { std::string l = line; while (l.size() && (uint8_t)l.back() <= 32) l.pop_back(); std::lock_guard g(m); todo.push_back(l); return true; } return false;
}

static uint32_t u(uint32_t a) { return ld<uint32_t>(a); }
static float f(uint32_t a) { return ld<float>(a); }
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

static void drop(Cpu& s, const Made& m) { __atomic_fetch_add((uint32_t*)G(m.count + 4), 1, __ATOMIC_SEQ_CST); slot(s, u(OBJECTS), 0x18, {m.v + 4, m.count, 0, 0});
    uint32_t mat = zeroed(64); slot(s, m.v + 4, 0x48, {mat}); sto<float>(mat + 48, f(mat + 48) + 2500); sto<float>(mat + 52, 1200); slot(s, m.v + 4, 0x40, {mat}); g_free(mat);          // and out of the way, as the game may keep it for a while
}
static void beside(Cpu& s, float side, float up) {             // puts the player at the driver's door of the last vehicle made, facing it; side: metres to the right of the seat
    uint32_t v = made.back().v, seat = u(v + 0x180), mat = zeroed(64); slot(s, v + 4, 0x48, {mat}); float rx = f(mat), rz = f(mat + 8), k = side > 0 ? 1 : -1, x = f(mat + 48), y = f(mat + 52), z = f(mat + 56);
    if (seat) x = f(seat + 0x78), y = f(seat + 0x7c) - 0.5f, z = f(seat + 0x80);
    rt_log("play: %s is at %.1f %.1f %.1f, up %.2f, its seat at %.1f %.1f %.1f", made.back().name.c_str(), f(mat + 48), f(mat + 52), f(mat + 56), f(mat + 20), x, y, z);
    float t[16] = {-rz * k, 0, rx * k, 0, 0, 1, 0, 0, rx * k, 0, rz * k, 0, x + rx * side, y + up, z + rz * side, 1}; memcpy(G(mat), t, 64); slot(s, u(WORLD), 0x20, {mat, 0, 0, 0}); g_free(mat);
}
static void place(Cpu& s, const float p[3]) { uint32_t mat = zeroed(64); memcpy(G(mat), G(rico() + MATRIX), 64); memcpy(G(mat + 48), p, 12); slot(s, u(WORLD), 0x20, {mat, 0, 0, 0}); g_free(mat); }
static void later(const std::string& line) { if (FILE* o = fopen(getenv("JC2_CMD"), "a")) { fprintf(o, "%s\n", line.c_str()); fclose(o); } }         // a command for window.cpp: buttons, pictures
static uint32_t riding() { uint32_t p = player(), r = rico(); return r && u(r + 0x2e0) ? u(p + 0x290) : 0; }                                             // the vehicle the player drives (+0x290 keeps the last one)

// tour PREFIX [part parts]: makes each vehicle type whose name has this in it, enters it, drives or flies it, leaves it, removes it, with pictures
static std::deque<std::string> tour; static int phase, tries; static uint64_t when; static float home[3], from[3]; static std::string shot;
static void tour_types(const char* prefix, int part, int parts) {
    static const char* const dlc[] = {"v999_", "v073_dlc", "v458_", "v027_dlc", "v105_", "tuktuk_dlc", "icecreamdlc"}; int n, k = 0; uint32_t a = types(n); bool fresh = tour.empty();
    for (int j = 0; j < n; j++) { std::string t = sstr(a + 0x28 * j + 12); if (t.find(prefix) == t.npos) continue; bool skip = false; for (auto d : dlc) skip |= t.find(d) != t.npos; if (!skip && k++ % parts == part) tour.push_back(t); }
    if (fresh) memcpy(home, G(rico() + MATRIX + 48), 12), phase = 0, when = 0;
}
static void go_on(Cpu& s) {
    if (tour.empty() || plat_ms() < when) return; uint64_t t = plat_ms(); auto next = [&](int p, int ms) { phase = p; when = t + ms; }; const std::string& nm = tour.front(); bool air = nm[0] == 'a'; float now[3]; memcpy(now, G(rico() + MATRIX + 48), 12);
    if (phase == 0) { size_t a = nm.find('.') + 1; shot = nm.substr(a, nm.rfind('.') - a); place(s, home); waits.push_back({nm, u(type_named(nm)), air ? 14.f : 9.f, 0, 1, t}); tries = 0; next(1, 300); }
    else if (phase == 1) { if (waits.empty()) { if (made.empty()) tour.pop_front(), next(0, 0); else later("shot " + shot + "_0"), next(2, 1200); } }
    else if (phase == 2) { static const float side[] = {-1.1f, 1.1f, 0, -1.9f, 0, 1.9f}, up[] = {0.2f, 0.2f, 2.2f, 0.2f, 4, 0.2f}; if (tries == 6) { rt_log("play: tour: %s: could not be entered", shot.c_str()); next(6, 0); } else beside(s, side[tries], up[tries]), tries++, next(3, 1500); }
    else if (phase == 3) { if (!riding()) later("shot " + shot + "_try" + std::to_string(tries)), later("pad y 200"); next(4, 2800); }
    else if (phase == 4) { if (!riding()) next(2, 0); else { memcpy(from, now, 12); later("shot " + shot + "_1"); later(air ? "trigger r 1 5000" : "trigger r 1 3000"); later("pad rb 2500"); next(7, 700); return; } }
    else if (phase == 7) { { later("shot " + shot + "_gun"); next(5, air ? 5000 : 3000); } }
    else if (phase == 5) { rt_log("play: tour: %s: entered at try %d, moved %.0f m, %.0f m up, health %.0f", shot.c_str(), tries, hypotf(now[0] - from[0], now[2] - from[2]), now[1] - from[1], f(rico() + 0xe8)); later("shot " + shot + "_2"); later("pad y 200"); next(6, 2500); }
    else { if (phase == 6 && riding()) rt_log("play: tour: %s: was not left", shot.c_str()); while (!made.empty()) drop(s, made.back()), made.pop_back(); tour.pop_front(); next(0, 800); if (tour.empty()) rt_log("play: tour: end"); }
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
    if (uint32_t g = u(MISSIONS)) rt_log("play: missions: current %s, progress shown %d, a save wanted %d", u(g + 0xd8) ? cs(u(g + 0xd8) + 0xbc) : "none", ld<uint8_t>(g + 0xdf), ld<uint8_t>(g + 0x454));
    uint32_t p = player(); rt_log("play: state: health %.0f, at %.0f %.0f %.0f, heat %.1f, money %d, chaos %d, people %d (near %d, dead %d), grenades %d %d, active slot %d, vehicle %x;%s", f(r + 0xe8), x, f(r + MATRIX + 52), z, f(u(HEAT) + 0x30), u(p + 0x3d0), u(p + 0x3d4), people, near_, dead, u(inv + 0xd4), u(inv + 0xd8), u(inv + 0x64), riding(), t.c_str());
}
// fight SECONDS: turns to the nearest living person again and again and fires what is in hand
static uint64_t fight_end, fight_next, fight_told;
static void fight(Cpu& s) {
    uint64_t t = plat_ms(); if (t > fight_end || t < fight_next) return; fight_next = t + 450; uint32_t cam = u(u(VIEW) + 0x10), r = rico(), w = u(WORLD); float best = 70, to[3] = {}, eye[3]; memcpy(eye, G(cam + 0x54), 12);
    for (uint32_t p = u(w + 0x10); p < u(w + 0x14); p += 4) { uint32_t c = u(p) - 0xf0; const float* at = (float*)G(c + MATRIX + 48); if (c == r || f(c + 0xe8) <= 0) continue; float d = hypotf(hypotf(at[0] - eye[0], at[2] - eye[2]), at[1] - eye[1]); if (d < best) best = d, memcpy(to, at, 12); }
    if (t - fight_told > 5000) fight_told = t, state(s);
    if (best < 70) {
        float x = to[0] - eye[0], y = to[1] + 1.1f - eye[1], z = to[2] - eye[2], fx = -f(cam + 0x44), fy = -f(cam + 0x48), fz = -f(cam + 0x4c), deg = 57.29578f; void win_look(float, float);
        win_look(atan2f(-x * fz + z * fx, x * fx + z * fz) * deg, (atan2f(y, hypotf(x, z)) - asinf(fy)) * deg); later("trigger r 1 300"); if (u(inventory() + 0x3c)) later("trigger l 1 300");
    }
    if (rand() % 8 == 0) later("pad x 150");                    // reloads
}
static uint32_t mission_named(const char* n) { uint32_t g = u(MISSIONS); for (uint32_t p = u(g + 0x28); p && p < u(g + 0x2c); p += 4) if (!strcmp(cs(u(p) + 0xbc), n)) return u(p); return 0; }
static uint32_t hashed(Cpu& s, const std::string& n) { uint32_t p = g_str(n.c_str()), h = rt_call(s, 0xa16340, {p, (uint32_t)n.size(), 0}, true); g_free(p); return h; }        // as the game names things
static bool icon(uint32_t hash, float at[3]) {                 // the place on the map of a mission or an objective
    uint32_t g = u(ICONS); for (uint32_t list : {g + 0x48, g + 0x28}) for (uint32_t p = u(list); p && p < u(list + 4); p += 4) { uint32_t o = u(p); if (o && u(o + 0x1c) == hash && (f(o + 0x10) || f(o + 0x18))) { memcpy(at, G(o + 0x10), 12); return true; } }
    return false;
}
static void warp(Cpu& s, float x, float y, float z) {          // with a loading screen, for far places (as 0x727fc0, which brings the player back after death)
    uint32_t mat = zeroed(64); memcpy(G(mat), G(rico() + MATRIX), 64); sto<float>(mat + 48, x); sto<float>(mat + 52, y); sto<float>(mat + 56, z);
    uint32_t g = u(GAME), q = zeroed(32), k = zeroed(4); event(s, "gui.loadingscreen.show"); sto<uint32_t>(0x105f754, 5); sto<uint8_t>(g + 0x15, 1); sto<uint8_t>(g + 0x3e9, 1);
    slot(s, u(WORLD), 0x20, {mat, 0, 0, 1}); on(s, 0x6a9560, g + 0x24, {q}); on(s, 0x81a1a0, q); for (int v : {0x19, 0x1a, 0x1b, 0x1e}) sto<uint8_t>(k, v), on(s, 0x634950, g + 0x24, {k}); g_free(q); g_free(k); g_free(mat);
}

// quest NAME... (-NAME: without moving to its objectives): goes through whole missions: to the one who gives it, start, then to each objective in turn, which is completed there by its event, to the end
static std::deque<std::string> quests; static int qphase, qdone, idle_; static uint64_t qwhen, qsince; static uint32_t money0, chaos0; static std::string goal; static bool stay; static int again;
static void quest(Cpu& s) {
    if (!quests.empty()) if (uint32_t w = u(WORLD)) for (uint32_t p = u(w + 0x10); p < u(w + 0x14); p += 4) if (uint32_t h = u(p) - 0xf0 + 0xe8; f(h) > 0 && f(h) < 400) sto<float>(h, 400);      // nobody dies: a mission fails with those it is about
    static uint64_t safe; if (!quests.empty() && plat_ms() > safe) { safe = plat_ms() + 700; event(s, "ply.makeinvulnerable"); if (f(rico() + 0xe8) > 0) sto<float>(rico() + 0xe8, 400); }      // a mission's scenes make the player vulnerable again
    if (quests.empty() || plat_ms() < qwhen) return; uint64_t t = plat_ms(); auto next = [&](int p, int ms) { qphase = p; qwhen = t + ms; }; const std::string nm = quests.front(); uint32_t o = mission_named(nm.c_str()), p = player();
    auto end = [&](const char* how) {
        int all = 0, done = 0; for (uint32_t q = u(o + 0xb0); q && q < u(o + 0xb4); q += 4) all++, done += ld<uint8_t>(u(q) + 0x21);
        rt_log("play: quest %s: %s after %d s; %d objectives completed here, %d of %d marked; valid %d active %d done %d, money %+d, chaos %+d, health %.0f", nm.c_str(), how, (int)(t - qsince) / 1000, qdone, done, all, ld<uint8_t>(o + 0xe0), ld<uint8_t>(o + 0xe1), ld<uint8_t>(o + 0xe2), u(p + 0x3d0) - money0, u(p + 0x3d4) - chaos0, f(rico() + 0xe8));
        later("shot " + nm + "_end"); if (ld<uint8_t>(o + 0xe1) && !ld<uint8_t>(o + 0xe2)) event(s, "msy.mission.forceabort"); next(6, 15000);
    };
    if (qphase == 6) { later("shot " + nm + "_after"); state(s); quests.pop_front(); next(0, 2000); if (quests.empty()) rt_log("play: quest: end"); return; }
    if (u(STATE) != 3 && t - qsince < 300000 && qphase) { next(qphase, 1000); return; }      // a loading screen or a menu
    if (!o) { rt_log("play: quest: no mission %s", nm.c_str()); quests.pop_front(); return; }
    float at[3]; const float* r = (float*)G(rico() + MATRIX + 48); auto far = [&] { return hypotf(at[0] - r[0], at[2] - r[2]); };
    if (qphase == 0) { qsince = t; qdone = idle_ = 0; money0 = u(p + 0x3d0); chaos0 = u(p + 0x3d4); if (icon(hashed(s, nm + "Emp"), at) || icon(hashed(s, nm), at)) { rt_log("play: quest %s: begins at %.0f %.0f %.0f", nm.c_str(), at[0], at[1], at[2]); if (far() > 100) warp(s, at[0], at[1] + 1.5f, at[2]); } next(1, 9000); }
    else if (qphase == 1) { on(s, 0x705e90, o, {1}); slot(s, o, 0x18); next(2, 3000); }
    else if (qphase == 2) { if (ld<uint8_t>(o + 0xe1) && ld<uint8_t>(o + 0x95)) rt_log("play: quest %s: started and loaded", nm.c_str()), next(3, 6000), later("shot " + nm + "_start"); else if (t - qsince > 60000) end("did not start"); else next(2, 500); }
    else if (ld<uint8_t>(o + 0xe2)) end("COMPLETED"); else if (!ld<uint8_t>(o + 0xe1)) end("no longer active"); else if (t - qsince > 420000) end("took too long");
    else if (qphase == 3) {                                     // the next objective
        goal.clear(); for (uint32_t q = u(o + 0xb0); q && q < u(o + 0xb4); q += 4) { uint32_t j = u(q); if (ld<uint8_t>(j + 0x20) && !ld<uint8_t>(j + 0x21)) { goal = cs(j + 8); break; } }
        if (goal.empty()) { later("pad a 200"); if (++idle_ > 14) end("STUCK: no objective is active"); else next(3, 2000); return; } idle_ = 0;
        bool known = !stay && icon(hashed(s, goal), at); rt_log("play: quest %s: objective %s, %s %.0f m away", nm.c_str(), goal.c_str(), known ? "" : "no place,", known ? far() : 0.f); if (known && far() > 400) warp(s, at[0], at[1] + 1.5f, at[2]), next(4, 10000); else { if (known && far() > 5) { at[1] += 1.5f; place(s, at); } next(4, 3500); }
    }
    else if (qphase == 4 && !stay && again < 3 && icon(hashed(s, goal), at) && far() > 300) { again++; rt_log("play: quest %s: still %.0f m away", nm.c_str(), far()); warp(s, at[0], at[1] + 1.5f, at[2]); next(4, 9000); }      // a scene came in between
    else if (qphase == 4) { again = 0; later("shot " + goal); later("pad a 200"); next(5, 700); }
    else if (qphase == 5) { event(s, ("msy." + goal + ".complete").c_str()); qdone++; next(3, 3500); }
}

// race NAME SECONDS VEHICLE: starts a race and is carried in a vehicle from one mark on the map to the next, over whatever is in between
static std::string race_name, race_car; static uint64_t race_end, race_next, race_told; static int race_at, race_marks; static std::vector<std::array<float, 3>> course;
static void race(Cpu& s) {
    uint64_t t = plat_ms(); if (race_name.empty() || t < race_next) return; uint32_t o = mission_named(race_name.c_str()), p = player(), g = u(ICONS); float at[3];
    if (!o) { rt_log("play: race: no mission %s", race_name.c_str()); race_name.clear(); return; }
    auto next = [&](int n, int ms) { race_at = n; race_next = t + ms; };
    if (race_at == 0) { if (icon(hashed(s, race_name + "Emp"), at) || icon(hashed(s, race_name), at)) warp(s, at[0], at[1] + 1.5f, at[2]); next(1, 10000); return; }
    if (race_at == 1) { money0 = u(p + 0x3d0); chaos0 = u(p + 0x3d4); on(s, 0x705e90, o, {1}); slot(s, o, 0x18); race_marks = 0; next(2, 5000); return; }
    bool done = ld<uint8_t>(o + 0xe2), over = done || !ld<uint8_t>(o + 0xe1) || t > race_end;
    if (over) { rt_log("play: race %s: %s, %d marks reached, money %+d, chaos %+d", race_name.c_str(), done || (int)(u(p + 0x3d0) - money0) >= 10000 ? "COMPLETED" : t > race_end ? "out of time" : "no longer active", race_marks, u(p + 0x3d0) - money0, u(p + 0x3d4) - chaos0); later("shot " + race_name + "_end"); race_name.clear(); return; }
    std::vector<uint32_t> all; for (uint32_t k = u(g + 0x48); k && k < u(g + 0x4c); k += 4) if (f(u(k) + 0x10)) all.push_back(u(k));
    const float* r = (float*)G(rico() + MATRIX + 48); auto from = [&](const float* a) { return hypotf(a[0] - r[0], a[2] - r[2]); };
    if (race_at == 2) {                                         // most marks are the checkpoints
        if (all.empty()) { next(2, 500); return; }
        uint32_t kind = 0; size_t most = 0; for (uint32_t k : all) { size_t c = 0; for (uint32_t l : all) c += u(l + 8) == u(k + 8); if (c > most) most = c, kind = u(k + 8); }
        course.clear(); for (uint32_t k : all) if (u(k + 8) == kind) course.push_back({f(k + 0x10), f(k + 0x14), f(k + 0x18)});
        size_t first = 0; for (size_t k = 0; k < course.size(); k++) if (from(course[k].data()) < from(course[first].data())) first = k;      // the start is the nearest
        rt_log("play: race %s: %d checkpoints, number %d of the list is the start, %.0f m away", race_name.c_str(), (int)course.size(), (int)first, from(course[first].data()));
        if (first + 1 == course.size()) std::reverse(course.begin(), course.end()); else std::rotate(course.begin(), course.begin() + first, course.end());
    }
    memcpy(at, course[std::min<size_t>(race_marks, course.size() - 1)].data(), 12);
    if (race_at == 2) { at[0] += 12; at[1] += 1; place(s, at); next(3, 2500); return; }
    if (race_at == 3) { later("spawn " + race_car + " 9"); next(4, 5000); return; }
    if (race_at == 4) { later("beside -1.1 0.2"); next(5, 1500); return; }
    if (race_at == 5) { later("pad y 200"); later("shot " + race_name + "_start"); next(6, 4500); return; }
    uint32_t v = riding(); if (!v) { rt_log("play: race %s: not in the vehicle", race_name.c_str()); next(4, 1000); return; }
    float x = at[0] - r[0], z = at[2] - r[2], d = hypotf(x, z), y = at[1] + 1 - r[1] + (d > 60 ? 25 : d * 0.3f);
    if (race_marks < (int)course.size() - 1 && d < 2.5f && fabsf(at[1] - r[1]) < 2.5f) { if (race_marks++ % 5 == 1) later("shot " + race_name + "_" + std::to_string(race_marks)); }
    if (t - race_told > 5000) race_told = t, rt_log("play: race %s: mark %d of %d is %.0f m away, at %.0f %.0f %.0f", race_name.c_str(), race_marks, (int)course.size(), d, r[0], r[1], r[2]);
    uint32_t vel = zeroed(16); float k = std::min(45.f, 8 + d) / std::max(d, 1.f); sto<float>(vel, x * k); sto<float>(vel + 4, std::max(-20.f, std::min(20.f, y * 1.5f))); sto<float>(vel + 8, z * k); slot(s, v, 0xa8, {vel}); g_free(vel); race_next = t + 30;
}

// ---- commands ----
static void run(Cpu& s, const std::string& line) {
    char a[32] = "", b[128] = ""; float x = 0, y = 0, z = 0; int n = sscanf(line.c_str(), "%31s %127s %f %f %f", a, b, &x, &y, &z); std::string c = a;
    if (c == "event") { uint32_t d = 0; if (n > 2) d = zeroed(16), sto<int>(d, (int)x); event(s, b, d); if (d) g_free(d); }
    else if (c == "time") { sto<float>(u(CLOCK) + 0x20, atof(b)); on(s, 0x903ae0, u(CLOCK)); }
    else if (c == "remove") { for (; !made.empty(); made.pop_back()) drop(s, made.back()); }
    else if (c == "beside" && !made.empty()) beside(s, n > 1 ? atof(b) : -2.5f, n > 2 ? x : 0.3f);
    else if (c == "launch" && !made.empty()) {                 // launch SPEED UP: throws the last vehicle made forward and up, in metres a second
        uint32_t v = made.back().v, mat = zeroed(64), vel = zeroed(16); slot(s, v + 4, 0x48, {mat}); float k = atof(b), fx = -f(mat + 32), fz = -f(mat + 40), l = hypotf(fx, fz); fx /= l; fz /= l; 
        sto<float>(vel, fx * k); sto<float>(vel + 4, x); sto<float>(vel + 8, fz * k); slot(s, v, 0xa8, {vel}); g_free(mat); g_free(vel);
    }
    else if (c == "tour") { tour_types(b, (int)x, n > 3 ? (int)y : 1); }
    else if (c == "pos") { if (uint32_t r = rico()) rt_log("play: player at %.1f %.1f %.1f, health %.2f, state %d", f(r + MATRIX + 48), f(r + MATRIX + 52), f(r + MATRIX + 56), f(r + 0xe8), u(STATE)); }
    else if (c == "tp" || c == "warp") {                       // tp x y z: at once. warp x y z: with a loading screen
        if (!rico()) return; float at[3] = {(float)atof(b), x, y}; if (c == "tp") place(s, at); else warp(s, at[0], at[1], at[2]);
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
    else if (c == "quest") { for (const char* p = line.c_str() + 5; *p;) { while (*p == ' ') p++; const char* e = p; while (*e && *e != ' ') e++; if (e > p) { if (*p == '-') stay = true, p++; quests.push_back({p, e}); } p = e; } }
    else if (c == "race") { char w[96] = ""; sscanf(line.c_str(), "%*s %*s %*s %95s", w); race_car = *w ? w : "lave\\lave.v002_sport.ee"; race_name = b, race_end = plat_ms() + 1000 * (n > 2 ? (int)x : 90), race_next = 0, race_at = 0; }
    else if (c == "guns") {                                     // guns N [BACK]: lists the fixed guns there are now and stands behind the one numbered N
        uint32_t end = g_alloc(16), mat = zeroed(64); g_free(end); int k = 0;
        for (uint32_t p = 0x1200000; p < end; p += 4) if (u(p) == 0xeb4154 && u(p + 4) == 0xe32834) {
            slot(s, p + 4, 0x48, {mat}); rt_log("play: gun %d is %x at %.0f %.0f %.0f", k, p, f(mat + 48), f(mat + 52), f(mat + 56));
            if (n > 1 && k == atoi(b)) { float back = n > 2 ? x : 1.2f, m2[3] = {f(mat + 48) + f(mat + 32) * back, f(mat + 52) + 0.3f, f(mat + 56) + f(mat + 40) * back}; place(s, m2); } k++;
        }
        g_free(mat); rt_log("play: %d fixed guns", k);
    }
    else if (c == "icons") { uint32_t g = u(ICONS); for (uint32_t p = u(g + 0x48); p && p < u(g + 0x4c); p += 4) { uint32_t o = u(p); rt_log("play: icon of %08x at %.0f %.0f %.0f, flags %x", u(o + 0x1c), f(o + 0x10), f(o + 0x14), f(o + 0x18), u(o + 0x30)); } }
    else if (c == "objectives") {                               // objectives NAME [next]: lists them; next: completes the ones that are active
        uint32_t o = mission_named(b); if (!o) { rt_log("play: no mission %s", b); return; } bool next = strstr(line.c_str(), " next"); std::vector<std::string> go;
        for (uint32_t p = u(o + 0xb0); p && p < u(o + 0xb4); p += 4) { uint32_t j = u(p); std::string nm = cs(j + 8); int act = ld<uint8_t>(j + 0x20), done = ld<uint8_t>(j + 0x21); rt_log("play: %s objective %s active %d completed %d", b, nm.c_str(), act, done); if (next && act && !done) go.push_back(nm); }
        for (auto& nm : go) rt_log("play: completing %s", nm.c_str()), event(s, ("msy." + nm + ".complete").c_str());
    }
    else if (c == "weapon") { const char* p = line.c_str() + 6; while (*p == ' ') p++; int at = atoi(p); while (*p && *p != ' ') p++; while (*p == ' ') p++; weapon(s, at, p); }
    else if (c == "fight") fight_end = plat_ms() + 1000 * atoi(b), fight_next = 0;
    else if (c == "grenades") { if (uint32_t inv = inventory()) on(s, 0x6fd3e0, inv, {(uint32_t)atoi(b), (uint32_t)x}), on(s, 0x8473a0, inv, {(uint32_t)atoi(b)}); }       // grenades KIND NUMBER; 0 grenades, 1 explosives with a trigger
    else if (c == "money") { if (uint32_t p = player()) sto<uint32_t>(p + 0x3d0, atoi(b)); }
    else if (c == "heat") { if (uint32_t h = u(HEAT)) sto<float>(h + 0x30, atof(b)); }
    else if (c == "state") state(s);
    else if (c == "dump") { if (FILE* o = fopen((rt_user + "/memory.bin").c_str(), "wb")) { std::vector<char> zero(0x10000); fwrite(zero.data(), 1, zero.size(), o); uint32_t end = g_alloc(16); fwrite(G(0x10000), 1, end - 0x10000, o); fclose(o); g_free(end); rt_log("play: memory saved"); } }
    else if (c == "peek") { uint32_t p = strtoul(b, 0, 16); rt_log("play: %08x: %08x %08x %08x %08x", p, u(p), u(p + 4), u(p + 8), u(p + 12)); }
    else if (c == "poke") { char v[32] = "0"; sscanf(line.c_str(), "%*s %*s %31s", v); sto<uint32_t>(strtoul(b, 0, 16), strtoul(v, 0, 16)); }
}
void play_tick(Cpu& s) {                                       // once a frame, from PeekMessage
    static const bool any = getenv("JC2_CMD"); if (!any) return; static bool busy; if (busy) return;
    std::deque<std::string> now; { std::lock_guard l(m); now.swap(todo); } if (now.empty() && waits.empty() && tour.empty() && quests.empty() && race_name.empty() && plat_ms() > fight_end) return;
    busy = true; Cpu keep = s; for (auto& l : now) run(s, l); if (in_play()) vehicles(s), go_on(s), quest(s), race(s), fight(s); uint32_t sp = s.esp; s = keep; if (sp != keep.esp) rt_log("play: the stack moved"); busy = false;
}
