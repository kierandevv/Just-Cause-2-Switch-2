// Direct3D 10 and DXGI as the game sees them: COM objects in guest memory whose methods are the functions below.
// Methods without a function here stop the program with their name.
#include "rt.h"
#include "d3d10.h"
#include "os.h"
#include <algorithm>
#include <map>
#include <mutex>
#include <utility>
uint32_t rt_proc(const std::string& name);
enum : uint32_t { OK = 0, NOINTERFACE = 0x80004002, FAIL = 0x80004005, NOT_FOUND = 0x887a0002, MORE_DATA = 0x887a0003 };
static std::recursive_mutex mx;                                 // for making objects and counting references; binding and drawing take no lock here
typedef std::lock_guard<std::recursive_mutex> Lock;

// ---- objects ----
struct Method { const char *iface, *name; int slot, words; };
#define M(i, k, n, w) {#i, #n, k, w},
static const Method METHODS[] = {
#include "d3d_methods.inc"
};
#undef M
#define M(i, k, n, w) W_##i##_##n = w,
enum {
#include "d3d_methods.inc"
};
#undef M
ObjEntry* d3d_objs; static uint32_t objs_used = 1; static std::vector<uint32_t> objs_free;
ObjEntry* d3d_entry(uint32_t p) { if (p < 0x10000) return nullptr; uint32_t k = ld<uint32_t>(p + 4); ObjEntry* e = &d3d_objs[k & (MAX_OBJS - 1)]; return e->p == p ? e : nullptr; }
static GfxState st;
static std::vector<D3dObj*> dying;                              // no longer referenced; Present destroys those that are not bound either
static D3dObj* make(const char* iface) {
    Lock l(mx); if (!d3d_objs) d3d_objs = (ObjEntry*)os_zeroed(MAX_OBJS * sizeof(ObjEntry));          // not before main has reserved the guest's memory
    static std::map<std::string, uint32_t> vt; uint32_t& v = vt[iface];
    if (!v) { v = g_alloc(4 * 100); for (auto& m : METHODS) if (!strcmp(m.iface, iface)) sto<uint32_t>(v + 4 * m.slot, rt_proc(std::string("d3d!") + iface + "." + m.name)); }
    D3dObj* o = new D3dObj; o->iface = iface; o->p = g_alloc(16); memset(G(o->p), 0, 16); sto<uint32_t>(o->p, v);
    uint32_t k; if (objs_free.empty()) k = objs_used++; else k = objs_free.back(), objs_free.pop_back();
    if (k >= MAX_OBJS) rt_log("STOP: too many Direct3D objects"), os_exit(5);
    sto<uint32_t>(o->p + 4, k); d3d_objs[k] = {o, o->p, 0}; return o;
}
static uint32_t give(uint32_t out, D3dObj* o) { if (out) sto<uint32_t>(out, o ? o->p : 0); return OK; }
static void check(D3dObj* o) { if (o->refs <= 0 && o->held <= 0 && !o->dying) o->dying = true, dying.push_back(o); }
static void hold(D3dObj*& slot, D3dObj* o) { Lock l(mx); if (o) o->held++; D3dObj* old = slot; slot = o; if (old) old->held--, check(old); }
// Bindings keep objects alive, as in Direct3D, without counting: an object whose last reference is gone is destroyed at the end
// of the first frame that finds it unbound. The game cannot bind it again meanwhile, as it has no reference to it.
static void sweep() {
    Lock l(mx); if (dying.empty()) return;
    static uint32_t round; static std::vector<D3dObj*> dead, keep; round++; dead.clear(); keep.clear();
    for (uint32_t p : st.obj) if (D3dObj* o = d3d_obj(p)) o->mark = round;
    for (size_t k = 0; k < dying.size(); k++) {                  // grows: a view's end may be its resource's
        D3dObj* o = dying[k]; if (o->refs > 0 || o->held > 0) { o->dying = false; continue; }
        if (o->mark == round) { keep.push_back(o); continue; }
        if (o->parent) hold(o->parent, nullptr);
        uint32_t n = ld<uint32_t>(o->p + 4); d3d_objs[n] = {}; objs_free.push_back(n); if (o->data) g_free(o->data);
        g_free(o->p); dead.push_back(o);
    }
    dying.swap(keep); if (!dead.empty()) gfx_destroyed(st, dead.data(), dead.size());
}
static D3dObj *device, *factory, *adapter, *output, *dxgi_device;
static D3dObj* only(D3dObj*& o, const char* iface) { Lock l(mx); if (!o) o = make(iface), o->held = 1; else o->refs++; return o; }      // one of each, never destroyed

#ifdef GFX_TIMING                                                // for measuring: time spent in these calls, without Present
#include <atomic>
#include <chrono>
#include <x86intrin.h>
static std::atomic<uint64_t> t_calls, t_cycles;
struct Timed { uint64_t a = __rdtsc(); ~Timed() { t_cycles.store(t_cycles.load(std::memory_order_relaxed) + __rdtsc() - a, std::memory_order_relaxed); t_calls.store(t_calls.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); } };
#define TIMED Timed timed;
static void timing(uint64_t in_present) {
    static uint32_t n; static uint64_t c0 = __rdtsc(), pr; static auto t0 = std::chrono::steady_clock::now(); pr += in_present; if (++n % 300) return;
    uint64_t c = __rdtsc(); auto t = std::chrono::steady_clock::now(); double ms = std::chrono::duration<double, std::milli>(t - t0).count() / (c - c0) / 300;
    rt_log("cpu: %.2f ms a frame in Direct3D calls without Present (%.2f), %.0f calls", t_cycles.exchange(0) * ms, pr * ms, t_calls.exchange(0) / 300.); pr = 0; c0 = c; t0 = t;
}
#else
#define TIMED
#endif
#define H(I, N) static uint32_t I##_##N##_(Cpu& s); \
    static void I##_##N(Cpu& s) { TIMED s.eax = I##_##N##_(s); s.esp += 4 + 4 * W_##I##_##N; } \
    static const Import T_##I##_##N[] = {{"d3d!" #I "." #N, I##_##N}}; IMPORTS(T_##I##_##N) static uint32_t I##_##N##_(Cpu& s)
#define THIS d3d_obj(ARG(0))
#define DEV(N) H(ID3D10Device, N)

// ---- what every object can do ----
typedef uint32_t (*Body)(Cpu&);
static uint32_t c_qi(Cpu& s) {
    uint32_t w = ld<uint32_t>(ARG(1)); D3dObj* o = THIS;        // an interface of the same object, known by its first word
    if (o == dxgi_device && (w == 0 || w == 0x9b7e4c0f)) return give(ARG(2), only(device, "ID3D10Device"));       // one object with two faces
    if (w == 0x54ec77fa && (o == device || o == dxgi_device)) return give(ARG(2), only(dxgi_device, "IDXGIDevice"));     // NVIDIA's HBAO asks for it
    if (w == 0 || (w >> 8 == 0x9b7e4c && w != 0x9b7e4c8f)) { o->refs++; return give(ARG(2), o); }
    rt_log("d3d: %s has no interface %08x", o->iface, w); sto<uint32_t>(ARG(2), 0); return NOINTERFACE;
}
static uint32_t c_addref(Cpu& s) { return ++THIS->refs; }
static uint32_t c_release(Cpu& s) { D3dObj* o = THIS; if (!o || o->refs <= 0) { rt_log("d3d: release of dead object %08x", ARG(0)); return 0; } uint32_t n = --o->refs; check(o); return n; }
static uint32_t c_ok(Cpu&) { return OK; }
static uint32_t c_desc(Cpu& s) { D3dObj* o = THIS; memcpy(G(ARG(1)), o->desc.data(), o->desc.size()); return OK; }
static uint32_t c_device(Cpu& s) { return give(ARG(1), only(device, "ID3D10Device")); }
static uint32_t c_resource(Cpu& s) { D3dObj* o = THIS->parent; o->refs++; return give(ARG(1), o); }
static const int NM = sizeof METHODS / sizeof *METHODS;
static Body bodies[NM];
template <int K> static void run(Cpu& s) { TIMED uint32_t r; { Lock l(mx); r = bodies[K](s); } s.eax = r; s.esp += 4 + 4 * METHODS[K].words; }
template <int K> static void reg_common() {
    static const std::map<std::string, Body> all = {{"QueryInterface", c_qi}, {"AddRef", c_addref}, {"Release", c_release}, {"SetPrivateData", c_ok}, {"SetPrivateDataInterface", c_ok}, {"SetEvictionPriority", c_ok}, {"GetDevice", c_device}, {"GetResource", c_resource}};
    auto& m = METHODS[K]; auto i = all.find(m.name); Body b = i != all.end() ? i->second : nullptr; bool dx = !strncmp(m.iface, "ID3D10", 6);
    if (dx && !strcmp(m.name, "GetDesc")) b = c_desc;
    if (!b || (!dx && !strcmp(m.name, "GetDevice"))) return;
    static std::string n = std::string("d3d!") + m.iface + "." + m.name; bodies[K] = b;
    static Import t = {n.c_str(), run<K>}; rt_imports(&t, 1);
}
template <int... K> static void reg_all(std::integer_sequence<int, K...>) { (reg_common<K>(), ...); }
__attribute__((constructor)) static void reg_methods() { reg_all(std::make_integer_sequence<int, NM>()); }

// ---- formats and layouts ----
FormatInfo d3d_format(uint32_t f) {
    static const struct { uint16_t lo, hi; uint8_t block, bytes; } T[] = {{1, 4, 1, 16}, {5, 8, 1, 12}, {9, 22, 1, 8}, {23, 47, 1, 4}, {48, 59, 1, 2}, {60, 65, 1, 1}, {67, 69, 1, 4}, {70, 72, 4, 8}, {73, 78, 4, 16}, {79, 81, 4, 8}, {82, 84, 4, 16}, {85, 86, 1, 2}, {87, 93, 1, 4}, {94, 99, 4, 16}};
    for (auto& t : T) if (f >= t.lo && f <= t.hi) return {t.block, t.bytes};
    rt_log("d3d: unknown format %u", f); return {1, 4};
}
uint32_t d3d_pitch(uint32_t f, uint32_t w) { auto i = d3d_format(f); return (w + i.block - 1) / i.block * i.bytes; }
Sub d3d_sub(const D3dObj* t, uint32_t sub) {                    // subresources in order, each 16-byte aligned
    uint32_t f = t->format(), b = d3d_format(f).block, n = t->mips(), off = 0;
    for (uint32_t k = 0;; k++) {
        uint32_t m = k % n; Sub s{off, 0, 0, std::max(1u, t->d(0) >> m), std::max(1u, t->height() >> m), std::max(1u, t->depth() >> m)};
        s.pitch = d3d_pitch(f, s.w); s.slice = s.pitch * ((s.h + b - 1) / b);
        if (k == sub) return s;
        off += (s.slice * s.d + 15) & ~15;
    }
}
uint32_t d3d_backing(D3dObj* o) {
    if (o->data) return o->data;
    uint32_t n = o->bytes; if (!n) { Sub l = d3d_sub(o, o->mips() * o->layers() - 1); n = l.offset + l.slice * l.d; }
    o->data = g_alloc(n, 16); if (o->data) memset(G(o->data), 0, n); return o->data;
}

// ---- DXGI ----
static void mode(uint32_t p, uint32_t w, uint32_t h, uint32_t f) { uint32_t v[7] = {w, h, 60, 1, f, 1, 0}; memcpy(G(p), v, 28); }
static const uint16_t MODES[][2] = {{1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
H(IDXGIFactory, EnumAdapters) { if (ARG(1)) { sto<uint32_t>(ARG(2), 0); return NOT_FOUND; } return give(ARG(2), only(adapter, "IDXGIAdapter")); }
H(IDXGIFactory, MakeWindowAssociation) { return OK; }
H(IDXGIDevice, GetAdapter) { return give(ARG(1), only(adapter, "IDXGIAdapter")); }
H(IDXGIDevice, GetParent) { return give(ARG(2), only(adapter, "IDXGIAdapter")); }
H(IDXGIAdapter, GetParent) { return give(ARG(2), only(factory, "IDXGIFactory")); }
H(IDXGIAdapter, CheckInterfaceSupport) { if (ARG(2)) sto<uint64_t>(ARG(2), 0x000a000000000000ull); return OK; }
H(IDXGIAdapter, GetDesc) {                                      // no real vendor, so the game takes no vendor-specific paths
    uint32_t p = ARG(1); memset(G(p), 0, 284); const char* n = "JC2 renderer"; for (int k = 0; n[k]; k++) sto<uint16_t>(p + 2 * k, n[k]);
    uint32_t v[7] = {0x1b36, 1, 0, 0, 1024u << 20, 0, 1024u << 20}; memcpy(G(p + 256), v, 28); return OK;
}
H(IDXGIAdapter, EnumOutputs) { if (ARG(1)) { sto<uint32_t>(ARG(2), 0); return NOT_FOUND; } return give(ARG(2), only(output, "IDXGIOutput")); }
H(IDXGIOutput, GetDesc) { uint32_t p = ARG(1); memset(G(p), 0, 96); sto<uint32_t>(p + 72, rt_width); sto<uint32_t>(p + 76, rt_height); sto<uint32_t>(p + 80, 1); sto<uint32_t>(p + 84, 1); sto<uint32_t>(p + 88, 1); return OK; }
H(IDXGIOutput, GetDisplayModeList) {
    uint32_t n = sizeof MODES / sizeof *MODES, out = ARG(4), have = ld<uint32_t>(ARG(3)); sto<uint32_t>(ARG(3), out ? std::min(n, have) : n);
    if (out) for (uint32_t k = 0; k < n && k < have; k++) mode(out + 28 * k, MODES[k][0], MODES[k][1], ARG(1));
    return out && have < n ? MORE_DATA : OK;
}
H(IDXGIOutput, FindClosestMatchingMode) { uint32_t i = ARG(1), f = ld<uint32_t>(i + 16); mode(ARG(2), ld<uint32_t>(i), ld<uint32_t>(i + 4), f ? f : 28); return OK; }
static void back_buffer(D3dObj* chain) {                        // a new one, as the chain's description says
    auto* d = (uint32_t*)chain->desc.data(); D3dObj* b = make("ID3D10Texture2D"); b->refs = 0; b->backbuffer = true;
    uint32_t t[11] = {d[0], d[1], 1, 1, d[4], d[7], d[8], 0, 0x20 | 8, 0, 0}; b->desc.assign((uint8_t*)t, (uint8_t*)t + 44); gfx_created(b); hold(chain->parent, b);
}
H(IDXGIFactory, CreateSwapChain) {
    D3dObj* o = make("IDXGISwapChain"); uint32_t p = ARG(2); o->desc.assign((uint8_t*)G(p), (uint8_t*)G(p) + 60); auto* d = (uint32_t*)o->desc.data();
    gfx_sizes(d[0], d[1]);
    rt_log("swap chain %ux%u format %u, %u samples, %u buffers, %s", d[0], d[1], d[4], d[7], d[10], d[12] ? "windowed" : "fullscreen");
    back_buffer(o); return give(ARG(3), o);
}
H(IDXGISwapChain, GetBuffer) { Lock l(mx); D3dObj* b = THIS->parent; b->refs++; return give(ARG(3), b); }
H(IDXGISwapChain, GetDesc) { memcpy(G(ARG(1)), THIS->desc.data(), 60); return OK; }
H(IDXGISwapChain, SetFullscreenState) { rt_log("fullscreen: %u", ARG(1)); return OK; }
H(IDXGISwapChain, GetFullscreenState) { if (ARG(1)) sto<uint32_t>(ARG(1), 0); if (ARG(2)) sto<uint32_t>(ARG(2), 0); return OK; }
H(IDXGISwapChain, GetContainingOutput) { return give(ARG(1), only(output, "IDXGIOutput")); }
H(IDXGISwapChain, ResizeBuffers) {                              // 0: as it was. What is left of the old back buffer lives until the game lets go of it
    D3dObj* o = THIS; auto* d = (uint32_t*)o->desc.data(); uint32_t w = ARG(2) ? ARG(2) : d[0], h = ARG(3) ? ARG(3) : d[1], f = ARG(4) ? ARG(4) : d[4];
    if (ARG(1)) d[10] = ARG(1);
    d[14] = ARG(5); if (o->parent->refs > 0) rt_log("d3d: resizing with %d references to the old back buffer", o->parent->refs);
    gfx_sizes(w, h); rt_log("swap chain %ux%u -> %ux%u, format %u", d[0], d[1], w, h, f); if (w == d[0] && h == d[1] && f == d[4]) return OK;
    d[0] = w; d[1] = h; d[4] = f; back_buffer(o); return OK;
}
H(IDXGISwapChain, ResizeTarget) { return OK; }
H(IDXGISwapChain, Present) {
#ifdef GFX_TIMING
    uint64_t a = __rdtsc(); sweep(); gfx_present(THIS->parent, ARG(1)); a = __rdtsc() - a; t_cycles -= a; timing(a); return OK;
#endif
    sweep(); gfx_present(THIS->parent, ARG(1)); return OK;
}

// ---- creating things ----
static uint32_t resource(Cpu& s, const char* iface, int words, int mip_at) {
    if (!ARG(3)) return 1;                                      // S_FALSE: the description was only checked
    D3dObj* o = make(iface); uint32_t p = ARG(1), init = ARG(2); o->desc.assign((uint8_t*)G(p), (uint8_t*)G(p) + 4 * words);
    auto* d = (uint32_t*)o->desc.data(); std::vector<SubData> v; bool buffer = mip_at < 0;
    if (buffer) o->bytes = d[0];
    else if (!d[mip_at]) { d[mip_at] = 1; for (uint32_t m = std::max({d[0], o->height(), o->depth()}); m > 1; m >>= 1) d[mip_at]++; }
    if (init) for (uint32_t k = 0, n = buffer ? 1 : o->mips() * o->layers(); k < n; k++, init += 12) v.push_back({ld<uint32_t>(init), ld<uint32_t>(init + 4), ld<uint32_t>(init + 8)});
    gfx_created(o, v.empty() ? nullptr : v.data()); return give(ARG(3), o);
}
DEV(CreateBuffer) { return resource(s, "ID3D10Buffer", 5, -1); }
DEV(CreateTexture1D) { return resource(s, "ID3D10Texture1D", 8, 1); }
DEV(CreateTexture2D) { return resource(s, "ID3D10Texture2D", 11, 2); }
DEV(CreateTexture3D) { return resource(s, "ID3D10Texture3D", 9, 3); }
static uint32_t view(Cpu& s, const char* iface, uint32_t size) {
    if (!ARG(3)) return 1;
    D3dObj* o = make(iface); hold(o->parent, d3d_obj(ARG(1)));
    if (uint32_t p = ARG(2)) o->desc.assign((uint8_t*)G(p), (uint8_t*)G(p) + size); else o->desc.assign(size, 0), o->whole = true;
    gfx_created(o); return give(ARG(3), o);
}
DEV(CreateShaderResourceView) { return view(s, "ID3D10ShaderResourceView", 24); }
DEV(CreateShaderResourceView1) { return view(s, "ID3D10ShaderResourceView", 24); }      // of 10.1, used for soft shading without edge smoothing; differs only in arrays of cubes
DEV(CreateRenderTargetView) { return view(s, "ID3D10RenderTargetView", 20); }
DEV(CreateDepthStencilView) { return view(s, "ID3D10DepthStencilView", 20); }
static uint32_t shader(Cpu& s, const char* iface) { if (!ARG(3)) return 1; D3dObj* o = make(iface); uint32_t p = ARG(1); o->code.assign((uint8_t*)G(p), (uint8_t*)G(p) + ARG(2)); gfx_created(o); return give(ARG(3), o); }
DEV(CreateVertexShader) { return shader(s, "ID3D10VertexShader"); }
DEV(CreatePixelShader) { return shader(s, "ID3D10PixelShader"); }
static uint32_t state(Cpu& s, const char* iface, uint32_t size) { if (!ARG(2)) return 1; if (size == 40 && getenv("JC2_STATES")) { uint32_t q = ARG(1); rt_log("raster state: bias %d (%08x) clamp %g slope %g", ld<int32_t>(q + 12), ld<uint32_t>(q + 12), ld<float>(q + 16), ld<float>(q + 20)); rt_where(); } D3dObj* o = make(iface); uint32_t p = ARG(1); o->desc.assign((uint8_t*)G(p), (uint8_t*)G(p) + size); gfx_created(o); return give(ARG(2), o); }
DEV(CreateBlendState) { return state(s, "ID3D10BlendState", 68); }
DEV(CreateDepthStencilState) { return state(s, "ID3D10DepthStencilState", 52); }
DEV(CreateRasterizerState) { return state(s, "ID3D10RasterizerState", 40); }
DEV(CreateSamplerState) { return state(s, "ID3D10SamplerState", 52); }
DEV(CreateQuery) { return state(s, "ID3D10Query", 8); }
DEV(CreateInputLayout) {
    if (!ARG(5)) return 1;
    D3dObj* o = make("ID3D10InputLayout"); uint32_t p = ARG(1);
    for (uint32_t k = 0; k < ARG(2); k++, p += 28) o->elements.push_back({cs(ld<uint32_t>(p)), ld<uint32_t>(p + 4), ld<uint32_t>(p + 8), ld<uint32_t>(p + 12), ld<uint32_t>(p + 16), ld<uint32_t>(p + 20), ld<uint32_t>(p + 24)});
    gfx_created(o); return give(ARG(5), o);
}
DEV(CheckFormatSupport) { sto<uint32_t>(ARG(2), 0x01ffffff); return OK; }
DEV(CheckMultisampleQualityLevels) { uint32_t n = ARG(2); sto<uint32_t>(ARG(3), n == 1 || n == 2 || n == 4 || n == 8); return OK; }
DEV(GetDeviceRemovedReason) { return OK; }
DEV(GetCreationFlags) { return 0; }
DEV(Flush) { return OK; }

// ---- mapping ----
static uint32_t map_tex(Cpu& s) {
    D3dObj* o = THIS; uint32_t sub = ARG(1), how = ARG(2), out = ARG(4); Sub l = d3d_sub(o, sub);
    uint32_t p = d3d_backing(o); if (!p) return FAIL;
    if (how == 1 || how == 3) gfx_read(o, sub);
    sto<uint32_t>(out, p + l.offset); sto<uint32_t>(out + 4, l.pitch); if (o->is("ID3D10Texture3D")) sto<uint32_t>(out + 8, l.slice);
    return OK;
}
H(ID3D10Buffer, Map) { D3dObj* o = THIS; uint32_t p = d3d_backing(o); if (!p) return FAIL; if (ARG(1) == 1 || ARG(1) == 3) gfx_read(o, 0); sto<uint32_t>(ARG(3), p); return OK; }
H(ID3D10Buffer, Unmap) { gfx_written(st, THIS, 0); return OK; }
H(ID3D10Texture2D, Map) { return map_tex(s); }
H(ID3D10Texture2D, Unmap) { gfx_written(st, THIS, ARG(1)); return OK; }
H(ID3D10Texture3D, Map) { return map_tex(s); }
H(ID3D10Texture3D, Unmap) { gfx_written(st, THIS, ARG(1)); return OK; }
H(ID3D10Buffer, GetType) { sto<uint32_t>(ARG(1), 1); return OK; }
H(ID3D10Texture2D, GetType) { sto<uint32_t>(ARG(1), 3); return OK; }
H(ID3D10Texture3D, GetType) { sto<uint32_t>(ARG(1), 4); return OK; }

// ---- binding: only remembered here, by guest address; the next draw passes on what has changed ----
static void range(Cpu& s, uint32_t to, uint32_t max) { uint32_t at = ARG(1), n = ARG(2), p = ARG(3); for (uint32_t k = 0; k < n && at + k < max; k++) st.set(to + at + k, p ? ld<uint32_t>(p + 4 * k) : 0); }
static void values(uint32_t at, uint32_t n, uint32_t p) { for (uint32_t k = 0; k < n; k++) st.put(at + k, ld<uint32_t>(p + 4 * k)); }
static void factor_one() { for (int k = 0; k < 4; k++) st.put(V_FACTOR + k, 0x3f800000); }
DEV(VSSetConstantBuffers) { range(s, S_CB, 14); return OK; }
DEV(PSSetConstantBuffers) { range(s, S_CB + 14, 14); return OK; }
DEV(VSSetShaderResources) { range(s, S_SRV, 128); return OK; }
DEV(PSSetShaderResources) { range(s, S_SRV + 128, 128); return OK; }
DEV(VSSetSamplers) { range(s, S_SAMP, 16); return OK; }
DEV(PSSetSamplers) { range(s, S_SAMP + 16, 16); return OK; }
DEV(VSSetShader) { st.set(S_VS, ARG(1)); return OK; }
DEV(PSSetShader) { st.set(S_PS, ARG(1)); return OK; }
DEV(GSSetShader) { if (ARG(1)) rt_log("d3d: geometry shader ignored"); return OK; }
DEV(GSSetConstantBuffers) { return OK; }
DEV(GSSetShaderResources) { return OK; }
DEV(GSSetSamplers) { return OK; }
DEV(IASetInputLayout) { st.set(S_LAYOUT, ARG(1)); return OK; }
DEV(IASetVertexBuffers) { range(s, S_VB, 16); for (uint32_t k = 0, at = ARG(1); k < ARG(2) && at + k < 16; k++) st.put(V_STRIDE + at + k, ld<uint32_t>(ARG(4) + 4 * k)), st.put(V_OFFSET + at + k, ld<uint32_t>(ARG(5) + 4 * k)); return OK; }
DEV(IASetIndexBuffer) { st.set(S_IB, ARG(1)); st.put(V_IBFORMAT, ARG(2)); st.put(V_IBOFFSET, ARG(3)); return OK; }
DEV(IASetPrimitiveTopology) { st.put(V_TOPOLOGY, ARG(1)); return OK; }
DEV(OMSetRenderTargets) { uint32_t n = ARG(1), p = ARG(2); for (uint32_t k = 0; k < 8; k++) st.set(S_RTV + k, k < n && p ? ld<uint32_t>(p + 4 * k) : 0); st.set(S_DSV, ARG(3)); return OK; }
DEV(OMSetBlendState) { st.set(S_BLEND, ARG(1)); if (uint32_t p = ARG(2)) values(V_FACTOR, 4, p); else factor_one(); st.put(V_MASK, ARG(3)); return OK; }
DEV(OMSetDepthStencilState) { st.set(S_DEPTH, ARG(1)); st.put(V_STENCIL, ARG(2)); return OK; }
DEV(RSSetState) { st.set(S_RASTER, ARG(1)); return OK; }
DEV(RSSetViewports) { if (ARG(1)) values(V_VIEWPORT, 6, ARG(2)); return OK; }
DEV(RSSetScissorRects) { if (ARG(1)) values(V_SCISSOR, 4, ARG(2)); return OK; }
DEV(SetPredication) { if (ARG(1)) rt_log("d3d: predication ignored"); return OK; }
// Asking for what is bound (NVIDIA's HBAO puts everything back after itself). Each object given out counts as one more reference.
static void ask(uint32_t to, uint32_t k) { if (!to) return; Lock l(mx); D3dObj* o = d3d_obj(st.obj[k]); if (o) o->refs++; give(to, o); }
static void ask_range(Cpu& s, uint32_t from, uint32_t max) { uint32_t at = ARG(1), n = ARG(2), p = ARG(3); for (uint32_t k = 0; p && k < n; k++) if (at + k < max) ask(p + 4 * k, from + at + k); else sto<uint32_t>(p + 4 * k, 0); }
static void ask_none(Cpu& s) { for (uint32_t k = 0; ARG(3) && k < ARG(2); k++) sto<uint32_t>(ARG(3) + 4 * k, 0); }
static void ask_values(uint32_t to, uint32_t at, uint32_t n) { for (uint32_t k = 0; to && k < n; k++) sto<uint32_t>(to + 4 * k, st.val[at + k]); }
static void ask_boxes(Cpu& s, uint32_t at, uint32_t n) {        // the first one is all we keep
    uint32_t have = ld<uint32_t>(ARG(1)), p = ARG(2); if (p && have) memset(G(p), 0, 4 * n * have), ask_values(p, at, n);
    sto<uint32_t>(ARG(1), p ? std::min(have, 1u) : 1);
}
DEV(VSGetConstantBuffers) { ask_range(s, S_CB, 14); return OK; }
DEV(PSGetConstantBuffers) { ask_range(s, S_CB + 14, 14); return OK; }
DEV(GSGetConstantBuffers) { ask_none(s); return OK; }
DEV(VSGetShaderResources) { ask_range(s, S_SRV, 128); return OK; }
DEV(PSGetShaderResources) { ask_range(s, S_SRV + 128, 128); return OK; }
DEV(GSGetShaderResources) { ask_none(s); return OK; }
DEV(VSGetSamplers) { ask_range(s, S_SAMP, 16); return OK; }
DEV(PSGetSamplers) { ask_range(s, S_SAMP + 16, 16); return OK; }
DEV(GSGetSamplers) { ask_none(s); return OK; }
DEV(VSGetShader) { ask(ARG(1), S_VS); return OK; }
DEV(PSGetShader) { ask(ARG(1), S_PS); return OK; }
DEV(GSGetShader) { return give(ARG(1), nullptr); }
DEV(IAGetInputLayout) { ask(ARG(1), S_LAYOUT); return OK; }
DEV(IAGetVertexBuffers) {
    if (ARG(3)) ask_range(s, S_VB, 16);
    if (ARG(1) < 16) { uint32_t n = std::min(ARG(2), 16 - ARG(1)); ask_values(ARG(4), V_STRIDE + ARG(1), n); ask_values(ARG(5), V_OFFSET + ARG(1), n); }
    return OK;
}
DEV(IAGetIndexBuffer) { ask(ARG(1), S_IB); ask_values(ARG(2), V_IBFORMAT, 1); ask_values(ARG(3), V_IBOFFSET, 1); return OK; }
DEV(IAGetPrimitiveTopology) { ask_values(ARG(1), V_TOPOLOGY, 1); return OK; }
DEV(OMGetRenderTargets) { for (uint32_t k = 0, p = ARG(2); p && k < ARG(1) && k < 8; k++) ask(p + 4 * k, S_RTV + k); ask(ARG(3), S_DSV); return OK; }
DEV(OMGetBlendState) { ask(ARG(1), S_BLEND); ask_values(ARG(2), V_FACTOR, 4); ask_values(ARG(3), V_MASK, 1); return OK; }
DEV(OMGetDepthStencilState) { ask(ARG(1), S_DEPTH); ask_values(ARG(2), V_STENCIL, 1); return OK; }
DEV(RSGetState) { ask(ARG(1), S_RASTER); return OK; }
DEV(RSGetViewports) { ask_boxes(s, V_VIEWPORT, 6); return OK; }
DEV(RSGetScissorRects) { ask_boxes(s, V_SCISSOR, 4); return OK; }
DEV(GetPredication) { if (ARG(2)) sto<uint32_t>(ARG(2), 0); return give(ARG(1), nullptr); }
static void clear_state() { for (uint32_t k = 0; k < S_OBJECTS; k++) st.set(k, 0); for (uint32_t k = 0; k < V_VALUES; k++) st.put(k, 0); st.put(V_MASK, ~0u); factor_one(); }
DEV(ClearState) { clear_state(); return OK; }

// ---- drawing and copying ----
DEV(Draw) { gfx_draw(st, {ARG(1), 1, ARG(2), 0, 0, false}); return OK; }
DEV(DrawIndexed) { gfx_draw(st, {ARG(1), 1, ARG(2), (int)ARG(3), 0, true}); return OK; }
DEV(DrawInstanced) { gfx_draw(st, {ARG(1), ARG(2), ARG(3), 0, ARG(4), false}); return OK; }
DEV(DrawIndexedInstanced) { gfx_draw(st, {ARG(1), ARG(2), ARG(3), (int)ARG(4), ARG(5), true}); return OK; }
DEV(ClearRenderTargetView) { gfx_clear(d3d_obj(ARG(1)), (float*)G(ARG(2))); return OK; }
DEV(ClearDepthStencilView) { gfx_clear_depth(d3d_obj(ARG(1)), ARG(2), ld<float>(s.esp + 4 + 12), ARG(4)); return OK; }
DEV(GenerateMips) { gfx_mips(d3d_obj(ARG(1))); return OK; }
DEV(UpdateSubresource) { gfx_update(d3d_obj(ARG(1)), ARG(2), ARG(3) ? (uint32_t*)G(ARG(3)) : nullptr, {ARG(4), ARG(5), ARG(6)}); return OK; }
DEV(CopySubresourceRegion) { uint32_t at[3] = {ARG(3), ARG(4), ARG(5)}; gfx_copy(d3d_obj(ARG(1)), ARG(2), at, d3d_obj(ARG(6)), ARG(7), ARG(8) ? (uint32_t*)G(ARG(8)) : nullptr); return OK; }
DEV(CopyResource) { D3dObj *a = d3d_obj(ARG(1)), *b = d3d_obj(ARG(2)); uint32_t z[3] = {}; for (uint32_t k = 0, n = a->bytes ? 1 : a->mips() * a->layers(); k < n; k++) gfx_copy(a, k, z, b, k, nullptr); return OK; }
DEV(ResolveSubresource) { gfx_resolve(d3d_obj(ARG(1)), ARG(2), d3d_obj(ARG(3)), ARG(4)); return OK; }

// ---- queries: answered at once, as if the GPU had already finished ----
H(ID3D10Query, Begin) { return OK; }
H(ID3D10Query, End) { return OK; }
H(ID3D10Query, GetDataSize) { return 8; }
H(ID3D10Query, GetData) {
    uint32_t p = ARG(1), n = ARG(2), t = THIS->d(0); if (!p) return OK;
    memset(G(p), 0, n); if (t == 0 && n >= 4) sto<uint32_t>(p, 1); else if (t == 1 && n >= 8) sto<uint64_t>(p, 1 << 20);     // finished; many pixels visible
    return OK;
}

// ---- entry points and matrix helpers ----
#define F(n) static void n(Cpu& s)
// a blob: {vtable, references, size, bytes...}
F(BlobAdd) { uint32_t p = ARG(0), n = ld<uint32_t>(p + 4) + 1; sto<uint32_t>(p + 4, n); RET(1, n); }
F(BlobRelease) { uint32_t p = ARG(0), n = ld<uint32_t>(p + 4) - 1; sto<uint32_t>(p + 4, n); if (!n) g_free(p); RET(1, n); }
F(BlobData) { RET(1, ARG(0) + 16); }
F(BlobSize) { RET(1, ld<uint32_t>(ARG(0) + 8)); }
static uint32_t blob(const std::vector<uint8_t>& v) {
    static uint32_t vt = [] { uint32_t t = g_alloc(20); const char* n[] = {"QueryInterface", "AddRef", "Release", "GetBufferPointer", "GetBufferSize"}; for (int k = 0; k < 5; k++) sto<uint32_t>(t + 4 * k, rt_proc(std::string("d3d!ID3D10Blob.") + n[k])); return t; }();
    if (v.empty()) return 0;
    uint32_t p = g_alloc(16 + v.size()); sto<uint32_t>(p, vt); sto<uint32_t>(p + 4, 1); sto<uint32_t>(p + 8, v.size()); memcpy(G(p + 16), v.data(), v.size()); return p;
}
F(CompileShader) {
    // The result is kept in the user folder, named after the source. Systems without a compiler load the file made on Windows.
    std::vector<uint8_t> code, text; uint64_t h = 0xcbf29ce484222325ull; auto mix = [&](const char* p, size_t n) { for (size_t k = 0; k < n; k++) h = (h ^ (uint8_t)p[k]) * 0x100000001b3ull; };
    mix(cs(ARG(0)), ARG(1)); mix(cs(ARG(5)), strlen(cs(ARG(5))) + 1); mix(cs(ARG(6)), strlen(cs(ARG(6)))); char name[40]; snprintf(name, sizeof name, "/hlsl_%016llx.dxbc", (unsigned long long)h); std::string path = rt_user + name;
    static bool none = getenv("JC2_NOHLSL"); bool ok = !none && os_compile_hlsl(cs(ARG(0)), ARG(1), cs(ARG(5)), cs(ARG(6)), code, text);
    if (ok) { if (FILE* f = fopen(path.c_str(), "rb")) fclose(f); else if (FILE* f = fopen((path + ".tmp").c_str(), "wb")) { bool good = fwrite(code.data(), 1, code.size(), f) == code.size(); good &= !fclose(f); if (good) os_replace((path + ".tmp").c_str(), path.c_str()); } }
    else if (FILE* f = fopen(path.c_str(), "rb")) { uint8_t b[4096]; for (size_t n; (n = fread(b, 1, sizeof b, f));) code.insert(code.end(), b, b + n); fclose(f); ok = code.size() > 32 && !memcmp(code.data(), "DXBC", 4); rt_log("shader from %s", path.c_str()); }
    if (!ok) rt_log("no compiled shader: make %s with the Windows version", name + 1);
    rt_log("compile %s shader, %u bytes of source: %s %.*s", cs(ARG(6)), ARG(1), ok ? "ok" : "failed", (int)text.size(), (char*)text.data());
    if (ARG(8)) sto<uint32_t>(ARG(8), blob(code));
    if (ARG(9)) sto<uint32_t>(ARG(9), blob(text));
    RET(10, ok ? OK : FAIL);
}
F(CreateDXGIFactory) { Lock l(mx); give(ARG(1), only(factory, "IDXGIFactory")); RET(2, OK); }
F(CreateDevice) { Lock l(mx); if (!gfx_init()) RET(5, FAIL); clear_state(); give(ARG(4), only(device, "ID3D10Device")); RET(5, OK); }
F(GetFeatureLevel1) { sto<uint32_t>(ARG(1), 0); RET(2, FAIL); }                                                // Direct3D 10.0 only, no 10.1
F(ImageInfo) {                                                  // DDS only: (bytes, size, pump, info, result)
    uint32_t p = ARG(0), o = ARG(3); if (ARG(1) < 128 || ld<uint32_t>(p) != 0x20534444) { rt_log("image info: not a DDS file"); RET(5, FAIL); }
    auto h = [&](int k) { return ld<uint32_t>(p + 4 * k); };     // the header as words; pixel format flags at 20
    uint32_t f = 0, cc = h(21), caps2 = h(28), array = 1, depth = 1, dim = 3;
    if (h(20) & 4) {
        static const uint32_t CC[][2] = {{0x31545844, 71}, {0x32545844, 74}, {0x33545844, 74}, {0x34545844, 77}, {0x35545844, 77}, {0x31495441, 80}, {0x55344342, 80}, {0x32495441, 83}, {0x55354342, 83}, {36, 11}, {110, 13}, {111, 54}, {112, 34}, {113, 10}, {114, 41}, {115, 16}, {116, 2}};
        if (cc == 0x30315844) f = h(32), array = h(35), dim = h(33); else for (auto& c : CC) if (c[0] == cc) f = c[1];
    } else if (h(20) & 0x80000) f = 0;
    else if (h(22) == 32) f = h(23) == 0x3ff || h(23) == 0x3ff00000 ? 24 : h(23) == 0xffff ? 35 : 28;                 // D3DX calls either byte order RGBA
    else if (h(22) == 16 || h(22) == 24) f = h(23) == 0xffff ? 11 : 28;                                               // as D3DX says: 16-bit colours become RGBA, and the game widens the data itself
    else if (h(22) == 8) { f = h(26) == 0xff && !h(23) ? 65 : 28; if (f == 28) rt_log("image info: 8-bit texture with masks %x %x", h(23), h(26)); }
    if (!f) { rt_log("image info: DDS format %08x, %u bits not known", cc, h(22)); RET(5, FAIL); }
    bool cube = caps2 & 0x200; if (caps2 & 0x200000) depth = h(6), dim = 4;
    uint32_t v[9] = {h(4), h(3), depth, cube ? 6 : array, std::max(1u, h(7)), cube ? 4u : 0u, f, dim, 4}; memcpy(G(o), v, 36);
    if (ARG(4)) sto<uint32_t>(ARG(4), OK);
    RET(5, OK);
}
typedef float M4[16];
static float* mat(uint32_t p) { return (float*)G(p); }
F(MatTranslation) { M4 m = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, ld<float>(s.esp + 8), ld<float>(s.esp + 12), ld<float>(s.esp + 16), 1}; memcpy(mat(ARG(0)), m, 64); RET(4, ARG(0)); }
F(MatScaling) { M4 m = {ld<float>(s.esp + 8), 0, 0, 0, 0, ld<float>(s.esp + 12), 0, 0, 0, 0, ld<float>(s.esp + 16), 0, 0, 0, 0, 1}; memcpy(mat(ARG(0)), m, 64); RET(4, ARG(0)); }
F(MatTranspose) { float* a = mat(ARG(1)); M4 m; for (int k = 0; k < 16; k++) m[k] = a[k % 4 * 4 + k / 4]; memcpy(mat(ARG(0)), m, 64); RET(2, ARG(0)); }
F(MatMultiply) { float *a = mat(ARG(1)), *b = mat(ARG(2)); M4 m; for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) m[r * 4 + c] = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c] + a[r * 4 + 3] * b[12 + c]; memcpy(mat(ARG(0)), m, 64); RET(3, ARG(0)); }
F(MatInverse) {                                                 // Gauss-Jordan with row pivoting; also gives the determinant
    float* a = mat(ARG(2)); double m[4][8], det = 1;
    for (int r = 0; r < 4; r++) for (int c = 0; c < 8; c++) m[r][c] = c < 4 ? a[r * 4 + c] : c - 4 == r;
    for (int c = 0; c < 4; c++) {
        int p = c; for (int r = c + 1; r < 4; r++) if (fabs(m[r][c]) > fabs(m[p][c])) p = r;
        if (m[p][c] == 0) { if (ARG(1)) sto<float>(ARG(1), 0); RET(3, 0); }
        if (p != c) { det = -det; for (int k = 0; k < 8; k++) std::swap(m[p][k], m[c][k]); }
        double d = m[c][c]; det *= d; for (int k = 0; k < 8; k++) m[c][k] /= d;
        for (int r = 0; r < 4; r++) if (r != c) { double f = m[r][c]; for (int k = 0; k < 8; k++) m[r][k] -= f * m[c][k]; }
    }
    if (ARG(1)) sto<float>(ARG(1), (float)det);
    float* o = mat(ARG(0)); for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) o[r * 4 + c] = (float)m[r][c + 4];
    RET(3, ARG(0));
}
F(Vec2Normalize) { float *v = mat(ARG(1)), *o = mat(ARG(0)); float x = v[0], y = v[1], l = sqrtf(x * x + y * y); if (l == 0) x = y = 0; else x /= l, y /= l; o[0] = x; o[1] = y; RET(2, ARG(0)); }
F(Vec4Transform) { float *v = mat(ARG(1)), *m = mat(ARG(2)), r[4]; for (int c = 0; c < 4; c++) r[c] = v[0] * m[c] + v[1] * m[4 + c] + v[2] * m[8 + c] + v[3] * m[12 + c]; memcpy(mat(ARG(0)), r, 16); RET(3, ARG(0)); }
static const Import T[] = {
    {"dxgi!CreateDXGIFactory", CreateDXGIFactory}, {"d3d10!D3D10CompileShader", CompileShader},
    {"d3d!ID3D10Blob.AddRef", BlobAdd}, {"d3d!ID3D10Blob.Release", BlobRelease}, {"d3d!ID3D10Blob.GetBufferPointer", BlobData}, {"d3d!ID3D10Blob.GetBufferSize", BlobSize},
#define X(n, f) {"d3dx10_42!" #n, f}
    X(D3DX10CreateDevice, CreateDevice), X(D3DX10GetFeatureLevel1, GetFeatureLevel1), X(D3DX10GetImageInfoFromMemory, ImageInfo), X(D3DXMatrixTranslation, MatTranslation), X(D3DXMatrixScaling, MatScaling), X(D3DXMatrixTranspose, MatTranspose), X(D3DXMatrixMultiply, MatMultiply), X(D3DXMatrixInverse, MatInverse), X(D3DXVec2Normalize, Vec2Normalize), X(D3DXVec4Transform, Vec4Transform),
};
IMPORTS(T)
