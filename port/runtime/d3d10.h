// What the Direct3D layer (d3d10.cpp) and the renderer (gfx.cpp) share.
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>
struct FormatInfo { uint32_t block, bytes; };                   // block side in pixels, bytes per block
struct Element { std::string semantic; uint32_t index, format, slot, offset, per_instance, step; };
struct D3dObj {
    const char* iface; uint32_t p = 0; int refs = 1, held = 0;  // the game's references; those of views and swap chains
    D3dObj* parent = nullptr;                                   // views and swap chains: the resource
    std::vector<uint8_t> desc, code; std::vector<Element> elements;                  // desc: the D3D10_*_DESC as the game gave it
    uint32_t data = 0, bytes = 0; bool backbuffer = false, whole = false, dying = false, gpu_wrote = false;            // data: guest copy of what the game can map
    uint32_t mark = 0;
    void* gpu = nullptr;
    bool is(const char* n) const { return !strcmp(iface, n); }
    uint32_t d(int k) const { return ((const uint32_t*)desc.data())[k]; }
    uint32_t mips() const { return is("ID3D10Texture2D") ? d(2) : is("ID3D10Texture3D") ? d(3) : is("ID3D10Texture1D") ? d(1) : 1; }
    uint32_t layers() const { return is("ID3D10Texture2D") ? d(3) : is("ID3D10Texture1D") ? d(2) : 1; }
    uint32_t format() const { return is("ID3D10Texture1D") ? d(3) : d(4); }          // of a texture
    uint32_t height() const { return is("ID3D10Texture1D") ? 1 : d(1); }
    uint32_t depth() const { return is("ID3D10Texture3D") ? d(2) : 1; }
};
// Guest objects are {vtable, index into this table, ...}: finding the host object takes two loads
struct ObjEntry { D3dObj* o; uint32_t p, dirty; };              // dirty: a dynamic buffer the game has rewritten and no draw has used since
static const uint32_t MAX_OBJS = 1 << 20;
extern ObjEntry* d3d_objs;
ObjEntry* d3d_entry(uint32_t guest);                            // null when there is no such object
inline D3dObj* d3d_obj(uint32_t guest) { ObjEntry* e = d3d_entry(guest); return e ? e->o : nullptr; }
struct SubData { uint32_t data, pitch, slice; };                // guest address
struct Sub { uint32_t offset, pitch, slice, w, h, d; };         // where a mip level sits in a texture's guest copy
// The device's state as numbered slots: objects (guest addresses on the game's side), then plain values
enum { S_VB = 0, S_IB = 16, S_LAYOUT, S_VS, S_PS, S_CB = 20, S_SRV = 48, S_SAMP = 304, S_RTV = 336, S_DSV = 344, S_BLEND, S_DEPTH, S_RASTER, S_OBJECTS };    // CB, SRV, SAMP: 14, 128, 16 for the vertex shader, then as many for the pixel shader
enum { V_STRIDE = 0, V_OFFSET = 16, V_IBFORMAT = 32, V_IBOFFSET, V_TOPOLOGY, V_MASK, V_STENCIL, V_FACTOR, V_VIEWPORT = 41, V_SCISSOR = 47, V_VALUES = 51 };
struct GfxState {                                               // with what has changed since the last draw
    uint32_t obj[S_OBJECTS], val[V_VALUES]; uint64_t obj_new[(S_OBJECTS + 63) / 64], val_new;
    void set(uint32_t k, uint32_t p) { if (obj[k] != p) obj[k] = p, obj_new[k >> 6] |= 1ull << (k & 63); }
    void put(uint32_t k, uint32_t v) { if (val[k] != v) val[k] = v, val_new |= 1ull << k; }
};
struct DrawCall { uint32_t count, instances, start; int32_t base; uint32_t first_instance; bool indexed; };
FormatInfo d3d_format(uint32_t format);
uint32_t d3d_pitch(uint32_t format, uint32_t width);
Sub d3d_sub(const D3dObj* texture, uint32_t subresource);
uint32_t d3d_backing(D3dObj* o);                                 // the guest copy, made on first use
extern uint32_t rt_width, rt_height;                            // what the game renders at; gfx_sizes decides
// renderer. All of it may be called from any of the game's threads.
bool gfx_init();
void gfx_sizes(uint32_t& w, uint32_t& h);                       // in: what the game asks for (or 0); out: the size it is to render at
void gfx_created(D3dObj* o, const SubData* init = nullptr);
void gfx_destroyed(GfxState& s, D3dObj* const* o, size_t n);    // no longer in use by the game, nor bound; the renderer deletes them
void gfx_written(GfxState& s, D3dObj* o, uint32_t sub);         // the game changed o->data
void gfx_read(D3dObj* o, uint32_t sub);                         // the game is about to read o->data
void gfx_update(D3dObj* o, uint32_t sub, const uint32_t* box, SubData from);
void gfx_copy(D3dObj* to, uint32_t to_sub, const uint32_t at[3], D3dObj* from, uint32_t from_sub, const uint32_t* box);   // box may be null
void gfx_resolve(D3dObj* to, uint32_t to_sub, D3dObj* from, uint32_t from_sub);
void gfx_mips(D3dObj* view);
void gfx_clear(D3dObj* view, const float color[4]);
void gfx_clear_depth(D3dObj* view, uint32_t flags, float depth, uint8_t stencil);
void gfx_draw(GfxState& s, const DrawCall& c);
void gfx_present(D3dObj* backbuffer, uint32_t interval);
