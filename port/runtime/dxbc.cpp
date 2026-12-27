#include "dxbc.h"
#if __has_include(<spirv/unified1/spirv.hpp>)                          // only needed where there is a renderer
#include <initializer_list>
#include <map>
#include <string.h>
#include <spirv/unified1/spirv.hpp>
#include <spirv/unified1/GLSL.std.450.h>
using namespace spv;
namespace {
typedef uint32_t U;
typedef std::vector<U> Words;
enum T { FLOAT, INT, UINT, BOOL };
struct Fail { std::string why; };

struct Operand {
    U type = 0, comps = 0, mode = 0, sel = 0, n = 0, mod = 0; U imm[4] = {};       // mod: 1 negate, 2 absolute, 3 both
    struct Index { U imm = 0; int rel = -1; } idx[3];                              // rel: register read (into Tr::rels), or -1
    U mask() const { return comps == 2 ? mode == 0 ? sel & 15 : 15 : comps == 1 ? 1 : 0; }
    U swz(int k) const { return comps != 2 ? 0 : mode == 1 ? sel >> (2 * k) & 3 : mode == 2 ? sel & 3 : k; }
};

struct Tr {
    ShaderInfo& in; Words w; Words head, names, decor, glob, fn; U next = 1; std::map<Words, U> uniq; std::map<U, bool> caps;
    std::vector<Operand> rels;
    U glsl = 0, main = 0, temps[256] = {}, vin[32] = {}, vout[32] = {}, depth_out = 0, cbs[14] = {}, srv[128] = {}, samp[16] = {}, icb = 0, icb_n = 0; Words iface, icb_data;
    T srv_type[128] = {};
    bool open = false;
    Tr(ShaderInfo& i) : in(i) {}

    // ---- building blocks ----
    static void put(Words& s, U op, const Words& a) { s.push_back((U)(a.size() + 1) << 16 | op); s.insert(s.end(), a.begin(), a.end()); }
    U id() { return next++; }
    U def(U op, Words a, int at) {                                                  // a type or constant, made once; at: where the result id goes
        Words k = a; k.push_back(op); U& r = uniq[k]; if (r) return r;
        r = id(); a.insert(a.begin() + at, r); put(glob, op, a); return r;
    }
    U ty(T t, U n = 1) {
        U b = t == FLOAT ? def(OpTypeFloat, {32}, 0) : t == BOOL ? def(OpTypeBool, {}, 0) : def(OpTypeInt, {32, t == INT}, 0);
        return n > 1 ? def(OpTypeVector, {b, n}, 0) : b;
    }
    U ptr(U cls, U t) { return def(OpTypePointer, {cls, t}, 0); }
    U con(T t, U bits) { return def(OpConstant, {ty(t), bits}, 1); }
    U cvec(T t, U n, U bits) { U c = con(t, bits); return n == 1 ? c : def(OpConstantComposite, [&] { Words a{ty(t, n)}; a.insert(a.end(), n, c); return a; }(), 1); }
    U var(U cls, U t, U init = 0) { U v = id(); Words a{ptr(cls, t), v, cls}; if (init) a.push_back(init); put(glob, OpVariable, a); if (cls == StorageClassInput || cls == StorageClassOutput) iface.push_back(v); return v; }
    void deco(U v, Words a) { a.insert(a.begin(), v); put(decor, OpDecorate, a); }
    void begin() { if (!open) label(id()); }
    void label(U l) { if (open) put(fn, OpBranch, {l}); put(fn, OpLabel, {l}); open = true; }
    void end(U op, const Words& a) { begin(); put(fn, op, a); open = false; }       // a block's last instruction
    U op(U o, U t, Words a) { begin(); U r = id(); a.insert(a.begin(), {t, r}); put(fn, o, a); return r; }
    U ext(U t, U f, Words a) { a.insert(a.begin(), {glsl, f}); return op(OpExtInst, t, a); }
    void store(U p, U v) { begin(); put(fn, OpStore, {p, v}); }
    U cast(U v, T from, T to, U n) { return from == to ? v : op(OpBitcast, ty(to, n), {v}); }
    U splat(U v, T t, U n) { return n == 1 ? v : op(OpCompositeConstruct, ty(t, n), Words(n, v)); }
    U mask_bits(U b, U n) { return op(OpSelect, ty(UINT, n), {b, cvec(UINT, n, ~0u), cvec(UINT, n, 0)}); }

    // ---- operands ----
    Operand operand(U& p) {
        Operand o; U t = w.at(p++); o.comps = t & 3; o.mode = t >> 2 & 3; o.sel = t >> 4 & 255; o.type = t >> 12 & 255; o.n = t >> 20 & 3;
        if (o.mode == 0) o.sel &= 15;
        for (U e = t; e >> 31;) { e = w.at(p++); if ((e & 63) == 1) o.mod = e >> 6 & 255; }
        if (o.type == 4) { if (o.comps == 2) for (U& v : o.imm) v = w.at(p++); else o.imm[0] = o.imm[1] = o.imm[2] = o.imm[3] = w.at(p++); }
        for (U k = 0; k < o.n; k++) {
            U r = t >> (22 + 3 * k) & 7;
            if (r == 0 || r == 3) o.idx[k].imm = w.at(p++);
            if (r == 1 || r > 3) throw Fail{"64-bit index"};
            if (r >= 2) { Operand x = operand(p); rels.push_back(x); o.idx[k].rel = (int)rels.size() - 1; }
        }
        return o;
    }
    U index(const Operand::Index& i) { U c = con(INT, i.imm); if (i.rel < 0) return c; Operand r = rels[i.rel]; U v = src(r, 1, INT); return i.imm ? op(OpIAdd, ty(INT), {v, c}) : v; }
    U whole(const Operand& o) {                                                     // the register as float4
        U f4 = ty(FLOAT, 4), i = o.idx[0].imm;
        switch (o.type) {
        case 0: if (i >= 256) throw Fail{"temp"}; return op(OpLoad, f4, {temps[i]});
        case 1: if (i >= 32 || !vin[i]) throw Fail{"input " + std::to_string(i)}; return op(OpLoad, f4, {vin[i]});
        case 2: return op(OpLoad, f4, {vout[i]});
        case 4: { Words a{f4}; for (U v : o.imm) a.push_back(con(FLOAT, v)); return def(OpConstantComposite, a, 1); }
        case 8: { if (i >= 14 || !cbs[i]) throw Fail{"constant buffer"}; U x = index(o.idx[1]); return op(OpLoad, f4, {op(OpAccessChain, ptr(StorageClassUniform, f4), {cbs[i], con(INT, 0), x})}); }
        case 9: { U x = index(o.idx[0]); return op(OpLoad, f4, {op(OpAccessChain, ptr(StorageClassPrivate, f4), {icb, x})}); }
        }
        throw Fail{"operand type " + std::to_string(o.type)};
    }
    U pick(U v, const Operand& o, U mask) {                                         // the components a write mask asks for, through the swizzle
        Words s; for (int k = 0; k < 4; k++) if (mask >> k & 1) s.push_back(o.swz(k));
        if (s.size() == 1) return op(OpCompositeExtract, ty(FLOAT), {v, s[0]});
        if (s == Words{0, 1, 2, 3}) return v;
        Words a{v, v}; a.insert(a.end(), s.begin(), s.end()); return op(OpVectorShuffle, ty(FLOAT, s.size()), a);
    }
    U src(const Operand& o, U mask, T t) {
        U n = __builtin_popcount(mask), v = pick(whole(o), o, mask);
        v = cast(v, FLOAT, t, n);
        if (o.mod & 2) v = t == FLOAT ? ext(ty(t, n), GLSLstd450FAbs, {v}) : ext(ty(t, n), GLSLstd450SAbs, {v});
        if (o.mod & 1) v = op(t == FLOAT ? OpFNegate : OpSNegate, ty(t, n), {v});
        return v;
    }
    void dst(const Operand& o, U v, T t, bool sat = false) {                        // v has one component per bit of the mask
        if (o.type == 13) return;
        U m = o.mask(), n = __builtin_popcount(m), f4 = ty(FLOAT, 4);
        if (sat) v = ext(ty(FLOAT, n), GLSLstd450NMin, {ext(ty(FLOAT, n), GLSLstd450NMax, {v, cvec(FLOAT, n, 0)}), cvec(FLOAT, n, 0x3f800000)});
        v = cast(v, t, FLOAT, n);
        if (o.type == 12) return store(depth_out, v);
        U p = o.type == 0 ? temps[o.idx[0].imm] : o.type == 2 ? vout[o.idx[0].imm] : 0; if (!p) throw Fail{"destination"};
        if (n == 4) return store(p, v);
        U old = op(OpLoad, f4, {p});
        if (n == 1) return store(p, op(OpCompositeInsert, f4, {v, old, (U)__builtin_ctz(m)}));
        Words a{old, v}; for (U k = 0, j = 4; k < 4; k++) a.push_back(m >> k & 1 ? j++ : k);
        store(p, op(OpVectorShuffle, f4, a));
    }
    U test(const Operand& o, bool nonzero) { return op(nonzero ? OpINotEqual : OpIEqual, ty(BOOL), {src(o, 1, UINT), con(UINT, 0)}); }

    // ---- declarations ----
    U image_type(U dim, T t) {
        U d = dim == 1 ? DimBuffer : dim == 2 || dim == 7 ? Dim1D : dim == 5 ? Dim3D : dim == 6 ? DimCube : Dim2D;
        if (d == DimBuffer) caps[CapabilitySampledBuffer] = true;
        if (d == Dim1D) caps[CapabilitySampled1D] = true;
        return def(OpTypeImage, {ty(t), d, 0, dim >= 7, dim == 4 || dim == 9, 1, ImageFormatUnknown}, 0);
    }
    U coords(U dim) { return dim == 1 || dim == 2 ? 1 : dim == 3 || dim == 4 || dim == 7 ? 2 : 3; }
    std::vector<ShaderSig> signature(const uint8_t* c, size_t n) {
        std::vector<ShaderSig> r; U k; memcpy(&k, c, 4);
        for (U e = 0; e < k && 8 + 24 * (e + 1) <= n; e++) { U v[6]; memcpy(v, c + 8 + 24 * e, 24); if (v[0] >= n) break; r.push_back({std::string((const char*)c + v[0], strnlen((const char*)c + v[0], n - v[0])), v[1], v[2], v[3], v[4], v[5] & 255}); }
        return r;
    }
    void binding(U v, U b) { deco(v, {DecorationDescriptorSet, b >= BIND_SRV}); deco(v, {DecorationBinding, b + (in.pixel ? BIND_STAGE : 0)}); }

    std::map<U, U> cb_types;                                                       // size -> block type
    std::map<U, U> interp;                                                         // pixel shader input register -> interpolation mode
    void declare(U o, U t, U p) {
        U f4 = ty(FLOAT, 4);
        if (o == 88) {                                                              // resource
            Operand r = operand(p); U i = r.idx[0].imm, dim = t >> 11 & 31, k = w.at(p) & 15; if (i >= 128) throw Fail{"resource"};
            T c = k == 3 ? INT : k == 4 ? UINT : FLOAT; srv_type[i] = c; in.srv[i] = dim; in.srv_type[i] = c;
            srv[i] = var(StorageClassUniformConstant, image_type(dim, c)); binding(srv[i], BIND_SRV + i);
        } else if (o == 89) {                                                       // constant buffer
            Operand r = operand(p); U i = r.idx[0].imm, n = r.idx[1].imm; if (i >= 14) throw Fail{"constant buffer"};
            if (!n) n = 4096;
            in.cb_size[i] = n; U& s = cb_types[n];                         // its own array type: the immediate buffer's must not have a stride
            if (!s) { U a = id(); put(glob, OpTypeArray, {a, f4, con(UINT, n)}); s = def(OpTypeStruct, {a}, 0); deco(a, {DecorationArrayStride, 16}), deco(s, {DecorationBlock}), put(decor, OpMemberDecorate, {s, 0, DecorationOffset, 0}); }
            cbs[i] = var(StorageClassUniform, s); binding(cbs[i], BIND_CB + i);
        } else if (o == 90) {                                                       // sampler
            Operand r = operand(p); U i = r.idx[0].imm; if (i >= 16) throw Fail{"sampler"};
            in.samp[i] = (t >> 11 & 15) == 1 ? 2 : 1; samp[i] = var(StorageClassUniformConstant, def(OpTypeSampler, {}, 0)); binding(samp[i], BIND_SAMP + i);
        } else if (o >= 98 && o <= 100) { Operand r = operand(p); interp[r.idx[0].imm] = t >> 11 & 15; }
        else if (o == 101 || o == 103) { Operand r = operand(p); if (r.type == 12 && !depth_out) { depth_out = var(StorageClassOutput, ty(FLOAT)); deco(depth_out, {DecorationBuiltIn, BuiltInFragDepth}); } }
        else if (o == 104) { U n = w.at(p); if (n > 256) throw Fail{"temps"}; for (U k = 0; k < n; k++) temps[k] = var(StorageClassPrivate, f4, cvec(FLOAT, 4, 0)); }
        else if (o == 105) throw Fail{"indexable temps"};
        else if (o >= 91 && o <= 94) throw Fail{"geometry shader declaration"};
    }
    void outputs() {
        U f4 = ty(FLOAT, 4);
        for (auto& e : in.out) {
            if (e.reg >= 32 || vout[e.reg]) continue;
            U v = vout[e.reg] = var(StorageClassOutput, f4);
            if (e.sysval == 1) deco(v, {DecorationBuiltIn, BuiltInPosition}), deco(v, {DecorationInvariant}); else if (in.dual && e.reg == 1) deco(v, {DecorationLocation, 0}), deco(v, {DecorationIndex, 1}); else deco(v, {DecorationLocation, e.reg});
        }
    }
    void inputs() {                                                                // copy into registers as Direct3D presents them
        U f4 = ty(FLOAT, 4);
        for (auto& e : in.in) {
            if (e.reg >= 32) continue;
            U n = __builtin_popcount(e.mask), v = 0; T t = e.type == 1 ? UINT : e.type == 2 ? INT : FLOAT; bool fresh = !vin[e.reg];
            if (fresh) vin[e.reg] = var(StorageClassPrivate, f4, cvec(FLOAT, 4, 0));
            if (in.pixel && e.sysval == 1) {                                        // w is the clip-space w
                U b = var(StorageClassInput, f4); deco(b, {DecorationBuiltIn, BuiltInFragCoord}); v = op(OpLoad, f4, {b});
                store(vin[e.reg], op(OpCompositeInsert, f4, {op(OpFDiv, ty(FLOAT), {con(FLOAT, 0x3f800000), op(OpCompositeExtract, ty(FLOAT), {v, 3})}), v, 3})); continue;
            }
            if (e.sysval == 9) { U b = var(StorageClassInput, ty(BOOL)); deco(b, {DecorationBuiltIn, BuiltInFrontFacing}); v = mask_bits(op(OpLoad, ty(BOOL), {b}), 1); t = UINT; }
            else if (e.sysval == 6 || e.sysval == 8) { U b = var(StorageClassInput, ty(INT)); deco(b, {DecorationBuiltIn, (U)(e.sysval == 6 ? BuiltInVertexIndex : BuiltInInstanceIndex)}); v = op(OpLoad, ty(INT), {b}); t = INT; }
            if (v) { store(vin[e.reg], op(OpCompositeInsert, f4, {cast(v, t, FLOAT, 1), op(OpLoad, f4, {vin[e.reg]}), (U)__builtin_ctz(e.mask | 16)})); continue; }
            if (e.sysval) throw Fail{"system value " + std::to_string(e.sysval)};
            if (!fresh) continue;                                                  // a second semantic in the same register
            (void)n; U b = var(StorageClassInput, ty(t, 4)); deco(b, {DecorationLocation, e.reg});
            if (in.pixel) { U m = interp.count(e.reg) ? interp[e.reg] : 2; if (m == 1 || t != FLOAT) deco(b, {DecorationFlat}); if (m == 4 || m == 5) deco(b, {DecorationNoPerspective}); if (m == 3 || m == 5) deco(b, {DecorationCentroid}); }
            store(vin[e.reg], cast(op(OpLoad, ty(t, 4), {b}), t, FLOAT, 4));
        }
    }

    // ---- code ----
    struct Block { bool loop; U other, merge, cont, header; bool has_else; };
    std::vector<Block> blocks;
    void leave(U target, U cond) { U a = id(), b = id(); begin(); put(fn, OpSelectionMerge, {b, 0}); end(OpBranchConditional, {cond, a, b}); label(a); if (target) end(OpBranch, {target}); else end(OpReturn, {}); label(b); }
    Block& loop() { for (size_t k = blocks.size(); k--;) if (blocks[k].loop) return blocks[k]; throw Fail{"break outside a loop"}; }

    void texture(U o, U offs, const std::vector<Operand>& a) {
        U i = a[2].idx[0].imm; if (i >= 128 || !srv[i]) throw Fail{"resource"};
        U dim = in.srv[i], nc = coords(dim), cm = (1u << nc) - 1, m = a[0].mask(), n = __builtin_popcount(m); T t = srv_type[i];
        U it = image_type(dim, t), img = op(OpLoad, it, {srv[i]}), res; Words x; U bits = 0;
        U on = dim == 7 ? 1 : dim == 8 || dim == 9 ? 2 : nc, off = 0;
        if (offs) { Words v{ty(INT, on)}; for (U k = 0; k < on; k++) v.push_back(con(INT, (U)((int)(offs << (19 - 4 * k)) >> 28))); off = on == 1 ? v[1] : def(OpConstantComposite, v, 1); }
        if (o == 45 || o == 46) {
            U c = src(a[1], cm, INT);
            if (o == 45 && dim != 1 && dim != 4 && dim != 9) bits |= ImageOperandsLodMask, x.push_back(src(a[1], 8, INT));
            if (off) bits |= ImageOperandsConstOffsetMask, x.push_back(off);
            if (dim == 4 || dim == 9) bits |= ImageOperandsSampleMask, x.push_back(o == 46 ? src(a[3], 1, INT) : con(INT, 0));
            Words v{img, c}; if (bits) v.push_back(bits), v.insert(v.end(), x.begin(), x.end());
            res = op(OpImageFetch, ty(t, 4), v);
        } else {
            U s = a[3].idx[0].imm; if (s >= 16 || !samp[s]) throw Fail{"sampler"};
            U si = op(OpSampledImage, def(OpTypeSampledImage, {it}, 0), {img, op(OpLoad, def(OpTypeSampler, {}, 0), {samp[s]})}), c = src(a[1], cm, FLOAT);
            bool cmp = o == 70 || o == 71, lod = o == 71 || o == 72 || o == 73 || !in.pixel;
            if (o == 74) bits |= ImageOperandsBiasMask, x.push_back(src(a[4], 1, FLOAT));
            if (o == 73) { U g = (1u << on) - 1; bits |= ImageOperandsGradMask; x.push_back(src(a[4], g, FLOAT)); x.push_back(src(a[5], g, FLOAT)); }
            else if (lod) bits |= ImageOperandsLodMask, x.push_back(o == 72 ? src(a[4], 1, FLOAT) : con(FLOAT, 0));
            if (off) bits |= ImageOperandsConstOffsetMask, x.push_back(off);
            Words v{si, c}; if (cmp) v.push_back(src(a[4], 1, FLOAT));
            if (bits) v.push_back(bits), v.insert(v.end(), x.begin(), x.end());
            if (cmp) { res = op(lod ? OpImageSampleDrefExplicitLod : OpImageSampleDrefImplicitLod, ty(FLOAT), v); return dst(a[0], splat(res, FLOAT, n), FLOAT, sat); }
            res = op(lod ? OpImageSampleExplicitLod : OpImageSampleImplicitLod, ty(t, 4), v);
        }
        dst(a[0], pick(cast(res, t, FLOAT, 4), a[2], m), FLOAT, sat && t == FLOAT);
    }
    bool sat = false;

    void step(U o, U t, U offs, std::vector<Operand>& a) {
        sat = t >> 13 & 1; bool nz = t >> 18 & 1;
        U m = a.empty() ? 0 : a[0].mask(), n = __builtin_popcount(m), F = ty(FLOAT, n), I = ty(INT, n), Un = ty(UINT, n), Bn = ty(BOOL, n);
        auto need = [&](size_t k) { if (a.size() < k) throw Fail{"operands"}; };
        auto f = [&](int k) { return src(a[k], m, FLOAT); }; auto i = [&](int k) { return src(a[k], m, INT); }; auto u = [&](int k) { return src(a[k], m, UINT); };
        auto outf = [&](U v) { dst(a[0], v, FLOAT, sat); }; auto fun = [&](U g) { need(2); outf(ext(F, g, {f(1)})); };
        auto cmp = [&](U c, bool fl) { need(3); U v = fl ? op(c, Bn, {f(1), f(2)}) : op(c, Bn, {i(1), i(2)}); dst(a[0], mask_bits(v, n), UINT); };
        auto dot = [&](U k) { need(3); outf(splat(op(OpDot, ty(FLOAT), {src(a[1], k, FLOAT), src(a[2], k, FLOAT)}), FLOAT, n)); };
        auto shift = [&](int k) { return op(OpBitwiseAnd, Un, {u(k), cvec(UINT, n, 31)}); };
        switch (o) {
        case 0: outf(op(OpFAdd, F, {f(1), f(2)})); break;
        case 1: dst(a[0], op(OpBitwiseAnd, Un, {u(1), u(2)}), UINT); break;
        case 60: dst(a[0], op(OpBitwiseOr, Un, {u(1), u(2)}), UINT); break;
        case 87: dst(a[0], op(OpBitwiseXor, Un, {u(1), u(2)}), UINT); break;
        case 59: dst(a[0], op(OpNot, Un, {u(1)}), UINT); break;
        case 2: end(OpBranch, {loop().merge}); break;
        case 3: leave(loop().merge, test(a.at(0), nz)); break;
        case 7: end(OpBranch, {loop().cont}); break;
        case 8: leave(loop().cont, test(a.at(0), nz)); break;
        case 11: outf(op(OpDPdx, F, {f(1)})); break;
        case 12: outf(op(OpDPdy, F, {f(1)})); break;
        case 13: { U x = id(), y = id(), c = test(a.at(0), nz); begin(); put(fn, OpSelectionMerge, {y, 0}); end(OpBranchConditional, {c, x, y}); label(x); put(fn, OpDemoteToHelperInvocationEXT, {}); label(y); caps[CapabilityDemoteToHelperInvocationEXT] = true; break; }
        case 14: outf(op(OpFDiv, F, {f(1), f(2)})); break;
        case 15: dot(3); break; case 16: dot(7); break; case 17: dot(15); break;
        case 31: { U c = test(a.at(0), nz); Block b{false, id(), id(), 0, 0, false}; U y = id(); begin(); put(fn, OpSelectionMerge, {b.merge, 0}); end(OpBranchConditional, {c, y, b.other}); label(y); blocks.push_back(b); break; }
        case 18: { Block& b = blocks.back(); if (open) end(OpBranch, {b.merge}); label(b.other); b.has_else = true; break; }
        case 21: { Block b = blocks.back(); blocks.pop_back(); if (open) end(OpBranch, {b.merge}); if (!b.has_else) label(b.other), end(OpBranch, {b.merge}); label(b.merge); break; }
        case 48: { Block b{true, 0, id(), id(), id(), false}; U y = id(); begin(); label(b.header); put(fn, OpLoopMerge, {b.merge, b.cont, 0}); end(OpBranch, {y}); label(y); blocks.push_back(b); break; }
        case 22: { Block b = blocks.back(); blocks.pop_back(); if (open) end(OpBranch, {b.cont}); label(b.cont); end(OpBranch, {b.header}); label(b.merge); break; }
        case 62: end(OpReturn, {}); break;
        case 63: leave(0, test(a.at(0), nz)); break;
        case 24: cmp(OpFOrdEqual, true); break; case 57: cmp(OpFUnordNotEqual, true); break; case 49: cmp(OpFOrdLessThan, true); break; case 29: cmp(OpFOrdGreaterThanEqual, true); break;
        case 32: cmp(OpIEqual, false); break; case 39: cmp(OpINotEqual, false); break; case 34: cmp(OpSLessThan, false); break; case 33: cmp(OpSGreaterThanEqual, false); break;
        case 79: dst(a[0], mask_bits(op(OpULessThan, Bn, {u(1), u(2)}), n), UINT); break; case 80: dst(a[0], mask_bits(op(OpUGreaterThanEqual, Bn, {u(1), u(2)}), n), UINT); break;
        case 25: fun(GLSLstd450Exp2); break; case 47: fun(GLSLstd450Log2); break; case 26: fun(GLSLstd450Fract); break; case 68: fun(GLSLstd450InverseSqrt); break; case 75: fun(GLSLstd450Sqrt); break;
        case 64: fun(GLSLstd450RoundEven); break; case 65: fun(GLSLstd450Floor); break; case 66: fun(GLSLstd450Ceil); break; case 67: fun(GLSLstd450Trunc); break;
        case 51: outf(ext(F, GLSLstd450NMin, {f(1), f(2)})); break; case 52: outf(ext(F, GLSLstd450NMax, {f(1), f(2)})); break;
        case 27: dst(a[0], op(OpConvertFToS, I, {f(1)}), INT); break; case 28: dst(a[0], op(OpConvertFToU, Un, {f(1)}), UINT); break;
        case 43: outf(op(OpConvertSToF, F, {i(1)})); break; case 86: outf(op(OpConvertUToF, F, {u(1)})); break;
        case 30: dst(a[0], op(OpIAdd, I, {i(1), i(2)}), INT); break; case 35: case 82: dst(a[0], op(OpIAdd, I, {op(OpIMul, I, {i(1), i(2)}), i(3)}), INT); break;
        case 36: dst(a[0], ext(I, GLSLstd450SMax, {i(1), i(2)}), INT); break; case 37: dst(a[0], ext(I, GLSLstd450SMin, {i(1), i(2)}), INT); break;
        case 83: dst(a[0], ext(Un, GLSLstd450UMax, {u(1), u(2)}), UINT); break; case 84: dst(a[0], ext(Un, GLSLstd450UMin, {u(1), u(2)}), UINT); break;
        case 40: dst(a[0], op(OpSNegate, I, {i(1)}), INT); break;
        case 38: case 81: { need(4); if (a[0].type != 13) throw Fail{"high half of a product"}; U k = a[1].mask(), c = __builtin_popcount(k); dst(a[1], op(OpIMul, ty(INT, c), {src(a[2], k, INT), src(a[3], k, INT)}), INT); break; }
        case 78: {                                                                 // by zero: all ones
            need(4); U v[2]; for (int k = 0; k < 2; k++) if (a[k].type != 13) { U q = a[k].mask(), c = __builtin_popcount(q), x = src(a[2], q, UINT), y = src(a[3], q, UINT), z = op(OpIEqual, ty(BOOL, c), {y, cvec(UINT, c, 0)}); v[k] = op(OpSelect, ty(UINT, c), {z, cvec(UINT, c, ~0u), op(k ? OpUMod : OpUDiv, ty(UINT, c), {x, op(OpSelect, ty(UINT, c), {z, cvec(UINT, c, 1), y})})}); }
            for (int k = 0; k < 2; k++) if (a[k].type != 13) dst(a[k], v[k], UINT);
            break;
        }
        case 41: dst(a[0], op(OpShiftLeftLogical, Un, {u(1), shift(2)}), UINT); break; case 42: dst(a[0], op(OpShiftRightArithmetic, I, {i(1), shift(2)}), INT); break; case 85: dst(a[0], op(OpShiftRightLogical, Un, {u(1), shift(2)}), UINT); break;
        case 50: outf(op(OpFAdd, F, {op(OpFMul, F, {f(1), f(2)}), f(3)})); break;
        case 54: outf(f(1)); break;
        case 55: outf(op(OpSelect, F, {op(OpINotEqual, Bn, {u(1), cvec(UINT, n, 0)}), f(2), f(3)})); break;
        case 56: outf(op(OpFMul, F, {f(1), f(2)})); break;
        case 77: { need(3); U v[2]; for (int k = 0; k < 2; k++) if (a[k].type != 13) { U q = a[k].mask(); v[k] = ext(ty(FLOAT, __builtin_popcount(q)), k ? GLSLstd450Cos : GLSLstd450Sin, {src(a[2], q, FLOAT)}); } for (int k = 0; k < 2; k++) if (a[k].type != 13) dst(a[k], v[k], FLOAT, sat); break; }
        case 45: case 46: case 69: case 70: case 71: case 72: case 73: case 74: need(3); texture(o, offs, a); break;
        case 61: {                                                                 // width, height, depth or layers, mip levels
            need(3); U r = a[2].idx[0].imm; if (r >= 128 || !srv[r]) throw Fail{"resource"};
            U d = in.srv[r], c = d == 6 ? 2 : coords(d), how = t >> 11 & 3; if (d == 1 || d == 4 || d == 9) throw Fail{"resinfo"};
            caps[CapabilityImageQuery] = true; U im = op(OpLoad, image_type(d, srv_type[r]), {srv[r]}), sz = op(OpImageQuerySizeLod, ty(INT, c), {im, src(a[1], 1, INT)}); Words v;
            for (U k = 0; k < 3; k++) v.push_back(k < c ? c == 1 ? sz : op(OpCompositeExtract, ty(INT), {sz, k}) : con(INT, 0));
            v.push_back(op(OpImageQueryLevels, ty(INT), {im})); U x = op(OpCompositeConstruct, ty(INT, 4), v);
            if (how == 2) x = cast(x, INT, FLOAT, 4); else { x = op(OpConvertSToF, ty(FLOAT, 4), {x}); if (how == 1) x = op(OpVectorShuffle, ty(FLOAT, 4), {op(OpFDiv, ty(FLOAT, 4), {cvec(FLOAT, 4, 0x3f800000), x}), x, 0, 1, 2, 7}); }
            dst(a[0], pick(x, a[2], m), FLOAT); break;
        }
        case 58: break;
        default: throw Fail{"instruction " + std::to_string(o)};
        }
    }

    void run(const uint8_t* c, size_t size, Words& out) {
        U n; if (size < 32 || memcmp(c, "DXBC", 4)) throw Fail{"not a shader"};
        memcpy(&n, c + 28, 4);
        for (U k = 0; k < n; k++) {
            U o, z; if (32 + 4 * k + 4 > size) throw Fail{"chunk table"};
            memcpy(&o, c + 32 + 4 * k, 4); if ((size_t)o + 8 > size) throw Fail{"chunk"}; memcpy(&z, c + o + 4, 4); if ((size_t)o + 8 + z > size) throw Fail{"chunk size"};
            const uint8_t* d = c + o + 8;
            if (!memcmp(c + o, "ISGN", 4)) in.in = signature(d, z); else if (!memcmp(c + o, "OSGN", 4)) in.out = signature(d, z);
            else if (!memcmp(c + o, "SHDR", 4) || !memcmp(c + o, "SHEX", 4)) { w.resize(z / 4); memcpy(w.data(), d, z & ~3u); }
        }
        if (w.size() < 2) throw Fail{"no code"};
        U kind = w[0] >> 16; if (kind > 1) throw Fail{"not a vertex or pixel shader"};
        in.pixel = kind == 0; w.resize(std::min<size_t>(w.size(), w[1]));
        glsl = id(); main = id(); U vt = def(OpTypeVoid, {}, 0), ft = def(OpTypeFunction, {vt}, 0);
        outputs(); put(fn, OpFunction, {vt, main, 0, ft}); label(id()); bool code = false;
        for (U p = 2, next_; p < w.size(); p = next_) {
            U t = w[p], o = t & 0x7ff, len = o == 53 ? w.at(p + 1) : t >> 24 & 127; if (!len || p + len > w.size()) throw Fail{"instruction length"};
            next_ = p + len;
            if (o == 53) {                                                         // custom data; class 3 is the immediate constant buffer
                if (t >> 11 != 3) continue;
                U f4 = ty(FLOAT, 4), k = (len - 2) / 4; Words a{def(OpTypeArray, {f4, con(UINT, k)}, 0)};
                for (U j = 0; j < k; j++) { Words v{f4}; for (U q = 0; q < 4; q++) v.push_back(con(FLOAT, w[p + 2 + 4 * j + q])); a.push_back(def(OpConstantComposite, v, 1)); }
                icb = var(StorageClassPrivate, a[0], def(OpConstantComposite, a, 1)); continue;
            }
            U q = p + 1, offs = 0; for (U e = t; e >> 31;) { e = w.at(q++); if ((e & 63) == 1) offs = e & 0x1ffe00; }
            if (o >= 88 && o <= 106) { declare(o, t, q); continue; }
            if (!code) inputs(), code = true;
            std::vector<Operand> a; while (q < next_) a.push_back(operand(q));
            step(o, t, offs, a);
        }
        if (!blocks.empty()) throw Fail{"open block"};
        if (open) end(OpReturn, {});
        put(fn, OpFunctionEnd, {});
        caps[CapabilityShader] = true;
        out = {MagicNumber, 0x10300, 0, next, 0};
        for (auto& k : caps) put(out, OpCapability, {k.first});
        auto text = [](const char* s) { Words r(strlen(s) / 4 + 1); memcpy(r.data(), s, strlen(s)); return r; };
        if (caps.count(CapabilityDemoteToHelperInvocationEXT)) put(out, OpExtension, text("SPV_EXT_demote_to_helper_invocation"));
        Words g = text("GLSL.std.450"); g.insert(g.begin(), glsl); put(out, OpExtInstImport, g);
        put(out, OpMemoryModel, {AddressingModelLogical, MemoryModelGLSL450});
        Words e{(U)(in.pixel ? ExecutionModelFragment : ExecutionModelVertex), main}, nm = text("main"); e.insert(e.end(), nm.begin(), nm.end()); e.insert(e.end(), iface.begin(), iface.end()); put(out, OpEntryPoint, e);
        if (in.pixel) put(out, OpExecutionMode, {main, ExecutionModeOriginUpperLeft});
        if (depth_out) put(out, OpExecutionMode, {main, ExecutionModeDepthReplacing});
        for (Words* s : {&decor, &glob, &fn}) out.insert(out.end(), s->begin(), s->end());
    }
};
}
bool dxbc_to_spirv(const uint8_t* code, size_t size, ShaderInfo& info, std::vector<uint32_t>& spirv, std::string& error) {
    try { Tr(info).run(code, size, spirv); return true; } catch (Fail& f) { error = f.why; } catch (std::exception& e) { error = e.what(); }
    return false;
}
#endif
