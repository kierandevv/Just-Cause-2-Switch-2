// ghost_api: the library the GOG version ships where the Steam version has steam_api. Same answers as GOG's own library
// gives without the Galaxy client, except that achievements and cloud files are kept in the user folder.
#include "rt.h"
#include "os.h"
#include <map>
#include <mutex>
#include <set>
#include <sys/stat.h>
#include <vector>
#define F(n) static void n(Cpu& s)
#define RETB(n, v) RET(n, (v) ? 1 : 0)
uint32_t rt_proc(const std::string& name);
static const uint32_t APP = 8190;                   // the game's own id: it passes 0x1ffe to RestartAppIfNecessary
static std::recursive_mutex mx;
#define LOCK std::lock_guard<std::recursive_mutex> lock(mx)

// ---- callbacks: {vtable, u8 flags, u32 id}; results are delivered by RunCallbacks ----
static std::multimap<uint32_t, uint32_t> handlers;  // id -> object
static std::vector<std::pair<uint32_t, std::vector<uint32_t>>> queue;
static void drop(uint32_t o) { for (auto i = handlers.begin(); i != handlers.end();) i = i->second == o ? handlers.erase(i) : std::next(i); }
F(Register) { LOCK; uint32_t o = ARG(0), id = ARG(1); sto<uint8_t>(o + 4, ld<uint8_t>(o + 4) | 1); sto<uint32_t>(o + 8, id); drop(o); handlers.insert({id, o}); CRET(0); }
F(Unregister) { LOCK; uint32_t o = ARG(0); sto<uint8_t>(o + 4, ld<uint8_t>(o + 4) & ~1); drop(o); CRET(0); }
F(RunCallbacks) {
    decltype(queue) q; { LOCK; q.swap(queue); }
    for (auto& [id, data] : q) {
        std::vector<uint32_t> to; { LOCK; for (auto [a, b] = handlers.equal_range(id); a != b; ++a) to.push_back(a->second); }
        uint32_t p = g_alloc(data.size() * 4); memcpy(G(p), data.data(), data.size() * 4);
        for (uint32_t o : to) { uint32_t c = s.ecx; s.ecx = o; rt_call(s, ld<uint32_t>(ld<uint32_t>(o) + 4), {p}); s.ecx = c; }
        g_free(p);
    }
    CRET(0);
}

// ---- achievements ----
static std::string ach_path() { return rt_user + "/achievements.txt"; }
static std::set<std::string>& ach() {
    static std::set<std::string> a = [] { std::set<std::string> r; char b[256]; if (FILE* f = fopen(ach_path().c_str(), "r")) { while (fscanf(f, "%255s", b) == 1) r.insert(b); fclose(f); } return r; }();
    return a;
}
F(RequestStats) { LOCK; queue.push_back({1101, {APP, 0, 1, 0, 0, 0}}); RET(0, 1); }
F(GetAch) { LOCK; sto<uint8_t>(ARG(1), ach().count(cs(ARG(0)))); RET(2, 1); }
F(SetAch) { LOCK; ach().insert(cs(ARG(0))); RET(1, 1); }
F(StoreStats) {
    LOCK; bool ok = false;
    if (FILE* f = fopen(ach_path().c_str(), "w")) { ok = true; for (auto& a : ach()) ok &= fprintf(f, "%s\n", a.c_str()) > 0; ok &= !fclose(f); }
    queue.push_back({1102, {APP, 0, ok ? 1u : 2u, 0}}); RETB(0, ok);
}

// ---- cloud files ----
static std::string cloud(uint32_t name) { std::string d = rt_user + "/cloud", n = cs(name); os_mkdir(d.c_str()); for (char& c : n) if (c == '/' || c == '\\' || c == ':') c = '_'; return d + "/" + n; }
F(FileWrite) {                                      // through a temporary file, so a crash cannot damage a save
    std::string p = cloud(ARG(0)), t = p + ".tmp"; int32_t n = ARG(2); bool ok = false;
    if (n >= 0) if (FILE* f = fopen(t.c_str(), "wb")) { ok = fwrite(G(ARG(1)), 1, n, f) == (size_t)n; ok &= !fclose(f); ok = ok && os_replace(t.c_str(), p.c_str()); }
    rt_log("cloud: write %s, %d bytes: %s", p.c_str(), n, ok ? "ok" : "failed"); RETB(3, ok);
}
F(FileSize) { struct stat st; RET(1, stat(cloud(ARG(0)).c_str(), &st) ? 0 : st.st_size); }
F(FileRead) { uint32_t n = 0; if (FILE* f = fopen(cloud(ARG(0)).c_str(), "rb")) { n = fread(G(ARG(1)), 1, ARG(2), f); fclose(f); } RET(3, n); }
F(FileExists) { struct stat st; RETB(1, !stat(cloud(ARG(0)).c_str(), &st)); }
F(Quota) { if (ARG(0)) sto<uint32_t>(ARG(0), 0x7fffffff); if (ARG(1)) sto<uint32_t>(ARG(1), 0x7fffffff); RET(2, 1); }

// ---- interfaces: objects whose vtables hold the functions below; empty slots stop the program with their name ----
template <int N, uint32_t V> static void ret(Cpu& s) { RET(N, V); }
F(Language) { static uint32_t p = g_str("english"); RET(0, p); }
F(Persona) { static uint32_t p = g_str("Player"); RET(0, p); }
F(Time) { RET(0, time(0)); }
F(UserId) { uint32_t r = ARG(0); sto<uint64_t>(r, 0); RET(1, r); }
static uint32_t object(const char* name, int slots) {
    LOCK; static std::map<std::string, uint32_t> made; uint32_t& o = made[name];
    if (!o) { o = g_alloc(16); uint32_t v = g_alloc(4 * slots); sto<uint32_t>(o, v); for (int k = 0; k < slots; k++) sto<uint32_t>(v + 4 * k, rt_proc(std::string("ghost_api!") + name + "." + std::to_string(k))); }
    return o;
}
#define O(n, slots) F(n) { CRET(object(#n, slots)); }
O(GhostApps, 8) O(GhostClient, 21) O(GhostFriends, 23) O(GhostRemoteStorage, 7) O(GhostUser, 3) O(GhostUserStats, 10) O(GhostUtils, 18)
static const Import T[] = {
#define A(n, f) {"ghost_api!GhostAPI_" #n, f}
    A(Init, (ret<0, 1>)), A(RestartAppIfNecessary, (ret<0, 0>)), A(Shutdown, (ret<0, 0>)), A(SetMiniDumpComment, (ret<0, 0>)), A(WriteMiniDump, (ret<0, 0>)), A(RegisterCallback, Register), A(UnregisterCallback, Unregister), A(RunCallbacks, RunCallbacks),
#define I(n) {"ghost_api!" #n, n}
    I(GhostApps), I(GhostClient), I(GhostFriends), I(GhostRemoteStorage), I(GhostUser), I(GhostUserStats), I(GhostUtils),
#define M(o, k, f) {"ghost_api!Ghost" #o "." #k, f}
    M(Apps, 0, (ret<0, 1>)), M(Apps, 4, Language), M(Apps, 7, (ret<1, 1>)),                // owned; language; owns this DLC
    M(Client, 20, (ret<1, 0>)), M(Friends, 0, Persona), M(User, 1, (ret<0, 1>)), M(User, 2, UserId),
    M(Utils, 3, Time), M(Utils, 9, (ret<0, APP>)), M(Utils, 17, (ret<0, 0>)),              // 17: no overlay
    M(UserStats, 0, RequestStats), M(UserStats, 6, GetAch), M(UserStats, 7, SetAch), M(UserStats, 9, StoreStats),
    M(RemoteStorage, 0, FileWrite), M(RemoteStorage, 1, FileSize), M(RemoteStorage, 2, FileRead), M(RemoteStorage, 3, FileExists), M(RemoteStorage, 6, Quota),
};
IMPORTS(T)
