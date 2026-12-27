// Commands for test runs (JC2_CMD, see window.cpp): they look into the game's memory and call its functions, to try the DLC items
// one after the other. Nothing here runs without that file. In the file's lines:
//   dlc mem <name>                   save the game's memory to the user folder, for tools/peek.py
//   dlc set <address> <value>        write a word; an address may be a chain: 118fb24+3570+3d0 is [[118fb24]+3570]+3d0
//   dlc get <address> [words]        log words, also as floats
//   dlc call <function> <ecx> [arguments]    all in hex; ecx may be a chain as well (its last link is an address, not followed); f:1.5 is a float, s:text a string, v:1,2,3 the address of a vector
//   dlc event <name> [value]         send one of the game's own events, such as msy.trigger_autosave
//   dlc buy <part of an entry's file name> [metres]    order from the black market; it is delivered so far in front of the player
//   dlc list                         the black market's DLC entries
//   dlc state                        what a save should hold: money, weapons, ammunition, beacons, parachute
#include "rt.h"
#include <mutex>
#include <sstream>
#include <vector>
extern uint32_t heap_top;
static std::mutex m; static std::vector<std::string> lines;
static bool good(uint32_t a) { return a >= 0x10000 && a < heap_top; }
static uint32_t chain(const std::string& t) {
    uint32_t a = 0; std::stringstream f(t); std::string p; bool first = true;
    while (std::getline(f, p, '+')) { if (!first) a = good(a) ? ld<uint32_t>(a) : 0; a += strtoul(p.c_str(), nullptr, 16); first = false; }
    return a;
}
static uint32_t value(const std::string& t) {
    if (!t.compare(0, 2, "s:")) return g_str(t.substr(2));
    if (!t.compare(0, 2, "f:")) { float f = strtof(t.c_str() + 2, nullptr); uint32_t v; memcpy(&v, &f, 4); return v; }
    if (!t.compare(0, 2, "v:")) { float v[3] = {}; sscanf(t.c_str() + 2, "%f,%f,%f", v, v + 1, v + 2); uint32_t p = g_alloc(16); memcpy(G(p), v, 12); return p; }
    return t.find('+') != std::string::npos ? chain(t) : strtoul(t.c_str(), nullptr, 16);
}
static uint32_t player() { return chain("118fb24+3570+0"); }
static std::string text(uint32_t p) { uint32_t n = ld<uint32_t>(p + 0x14); return ld<uint32_t>(p + 0x18) >= 16 ? cs(ld<uint32_t>(p + 4)) : n < 16 ? cs(p + 4) : "?"; }
static uint32_t entry(int cat, int i) { uint32_t l = player() + 0x3ec + cat * 16; uint32_t a = ld<uint32_t>(l + 4), b = ld<uint32_t>(l + 8); return i >= 0 && a + i * 320 < b ? a + i * 320 : 0; }
static void state() {
    uint32_t p = player(), c = ld<uint32_t>(p + 0x48), w = ld<uint32_t>(c + 0x484); std::string t; char h[96]; if (!good(w)) return rt_log("dlc: no player");
    for (int k = 0; k < 5; k++) { uint32_t g = ld<uint32_t>(w + 0x3c + k * 8), i = good(g) ? ld<uint32_t>(g + 0x224) : 0; if (good(i)) snprintf(h, 96, " [%d]=%u", k, ld<uint32_t>(i)), t += h; }
    t += ", ammunition"; for (int k = 1; k < 20; k++) if (uint32_t n = ld<uint32_t>(w + 0x78 + 4 * k)) snprintf(h, 96, " %d:%d", k, n), t += h;
    snprintf(h, 96, ", slot %d, beacons %d, parachute %08x", ld<uint32_t>(w + 0x64), ld<uint32_t>(w + 0xdc), ld<uint32_t>(p + 0x2bc)); t += h;
    rt_log("dlc: state: money %d, weapons%s; at %.0f %.0f %.0f", ld<uint32_t>(p + 0x3d0), t.c_str(), ld<float>(c + 0x18c), ld<float>(c + 0x190), ld<float>(c + 0x194));
}
static void run(Cpu& s, const std::string& line) {
    std::stringstream f(line); std::string dlc, c, a, b; f >> dlc >> c >> a;
    if (c == "mem") {
        if (FILE* o = fopen((rt_user + "/" + a + ".bin").c_str(), "wb")) { fseek(o, 0x10000, SEEK_SET); fwrite(G(0x10000), 1, heap_top - 0x10000, o); fclose(o); rt_log("dlc: memory saved"); }
    } else if (c == "set") { uint32_t p = chain(a); f >> b; if (good(p)) { rt_log("dlc: %08x was %08x", p, ld<uint32_t>(p)); sto<uint32_t>(p, value(b)); } else rt_log("dlc: no such address"); }
    else if (c == "get") {
        uint32_t p = chain(a); int n = 1; f >> n; std::string t; char h[64];
        for (int k = 0; k < n && good(p); k++, p += 4) snprintf(h, 64, " %08x(%g)", ld<uint32_t>(p), ld<float>(p)), t += h;
        rt_log("dlc: %s%s", a.c_str(), t.c_str());
    } else if (c == "call") {
        uint32_t fn = strtoul(a.c_str(), nullptr, 16), arg[8], n = 0; f >> b; uint32_t self_ = value(b); while (n < 8 && f >> b) arg[n++] = value(b);
        Cpu was = s; uint32_t sp = s.esp; for (uint32_t k = n; k--;) s.esp -= 4, sto<uint32_t>(s.esp, arg[k]);
        s.esp -= 4; sto<uint32_t>(s.esp, 0xfd000000); s.ecx = self_; jc2_dispatch(s, fn);
        rt_log("dlc: %x(%x) gave %x, stack %d", fn, self_, s.eax, (int)(sp - s.esp)); uint32_t r = s.eax; s = was; s.eax = r;
    } else if (c == "event") {                       // one of the names the game sends itself, such as msy.trigger_autosave
        static uint32_t none = g_str(""); uint32_t arg = f >> b ? value(b) : 0, p = g_alloc(4); sto<uint32_t>(p, arg); rt_call(s, 0x4e88b0, {g_str(a), none, p}, true); rt_log("dlc: event %s", a.c_str());
    } else if (c == "state") state();
    else if (c == "list") { for (int k = 0; k < 2; k++) for (int i = 0; uint32_t e = entry(k, i); i++) rt_log("dlc: %d %d: %s, %s, %d", k, i, text(e + 0x60).c_str(), text(e + 0x44).c_str(), ld<uint32_t>(e + 0xc)); }
    else if (c == "buy") {
        int cat = 0, i = 0; float d = 4; f >> d; uint32_t e = 0;       // the list's order is not the same in every run
        for (int k = 0; k < 2 && !e; k++) for (int n = 0; uint32_t x = entry(k, n); n++) if (text(x + 0x44).find(a) != std::string::npos) { e = x; cat = k; i = n; break; }
        uint32_t body = ld<uint32_t>(player() + 0x48), at[3]; if (!e) return rt_log("dlc: no such entry");
        for (int k = 0; k < 3; k++) at[k] = body + 0x17c + 4 * k;
        uint32_t market = ld<uint32_t>(0x118fb30); sto<uint8_t>(market + 0x14, 1); sto<uint8_t>(market + 0x16, 1); int before = ld<uint32_t>(player() + 0x3d0);
        for (int k = 0; k < 3; k++) sto<float>(market + 0x41c + 4 * k, ld<float>(at[k] + 16) - d * ld<float>(at[k]));
        rt_call(s, 0x77b1f0, {(uint32_t)cat, (uint32_t)i}); rt_log("dlc: ordered %s for %d of %d", text(e + 0x60).c_str(), before - (int)ld<uint32_t>(player() + 0x3d0), before);
    } else rt_log("dlc: what is %s?", c.c_str());
}
bool test_line(const char* line) { if (strncmp(line, "dlc ", 4)) return false; std::string t = line; while (!t.empty() && (t.back() == '\n' || t.back() == '\r')) t.pop_back(); std::lock_guard l(m); lines.push_back(t); return true; }
void test_run() {                                   // on the game's own thread, between two frames
    std::vector<std::string> now; { std::lock_guard l(m); now.swap(lines); }
    if (self) for (auto& t : now) run(self->cpu, t);
}
