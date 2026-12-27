// MSVCP80: std::string / std::wstring with the VS2005 layout {alloc, buf[16] or pointer, size, capacity}.
#include "rt.h"
#include <algorithm>
#include <string.h>
#define F(n) static void n(Cpu& s)
static uint32_t len(uint32_t t) { return ld<uint32_t>(t + 20); }
static uint32_t cap(uint32_t t) { return ld<uint32_t>(t + 24); }
template <class C> static uint32_t ptr(uint32_t t) { return cap(t) >= 16 / sizeof(C) ? ld<uint32_t>(t + 4) : t + 4; }
template <class C> static void init(uint32_t t) { sto<uint32_t>(t + 20, 0); sto<uint32_t>(t + 24, 16 / sizeof(C) - 1); sto<C>(t + 4, 0); }
template <class C> static void grow(uint32_t t, uint32_t n) {
    if (n <= cap(t)) return;
    uint32_t c = std::max(n | 15, cap(t) + cap(t) / 2), p = g_alloc((c + 1) * sizeof(C)), o = ptr<C>(t);
    memcpy(G(p), G(o), (len(t) + 1) * sizeof(C)); if (o != t + 4) g_free(o); sto<uint32_t>(t + 4, p); sto<uint32_t>(t + 24, c);
}
template <class C> static void set(uint32_t t, const std::basic_string<C>& v) { grow<C>(t, v.size()); memcpy(G(ptr<C>(t)), v.c_str(), (v.size() + 1) * sizeof(C)); sto<uint32_t>(t + 20, v.size()); }
template <class C> static void tidy(uint32_t t) { if (ptr<C>(t) != t + 4) g_free(ld<uint32_t>(t + 4)); init<C>(t); }
static std::string str(uint32_t t) { return std::string(cs(ptr<char>(t)), len(t)); }
static void make(uint32_t t, const std::string& v) { init<char>(t); set<char>(t, v); }
static std::string sub(uint32_t t, uint32_t p, uint32_t n) { std::string v = str(t); return p > v.size() ? "" : v.substr(p, n); }
#define SELF s.ecx
#define TH(n) RET(n, t)
#define FN(name, n, body) F(name) { uint32_t t = SELF; body; TH(n); }
FN(dtor, 0, tidy<char>(t)) FN(ctor, 0, init<char>(t)) FN(ctor_p, 1, make(t, cs(ARG(0)))) FN(ctor_s, 1, make(t, str(ARG(0))))
FN(as_s, 1, set<char>(t, str(ARG(0)))) FN(as_p, 1, set<char>(t, std::string(cs(ARG(0))))) FN(as_c, 1, set<char>(t, std::string(1, (char)ARG(0))))
FN(as_it, 4, set<char>(t, std::string(cs(ARG(1)), ARG(3) - ARG(1))))
FN(ap_s, 1, set<char>(t, str(t) + str(ARG(0)))) FN(ap_p, 1, set<char>(t, str(t) + cs(ARG(0)))) FN(ap_pn, 2, set<char>(t, str(t) + std::string(cs(ARG(0)), ARG(1))))
FN(ap_nc, 2, set<char>(t, str(t) + std::string(ARG(0), (char)ARG(1)))) FN(ap_c, 1, { uint32_t n = len(t); grow<char>(t, n + 1); char* p = cs(ptr<char>(t)); p[n] = (char)ARG(0); p[n + 1] = 0; sto<uint32_t>(t + 20, n + 1); })
FN(clear, 0, set<char>(t, std::string())) FN(tidy_, 2, if (ARG(0) & 255) tidy<char>(t); else init<char>(t)) FN(reserve, 1, grow<char>(t, ARG(0))) FN(resize, 1, { std::string v = str(t); v.resize(ARG(0)); set<char>(t, v); })
FN(rep_p, 3, { std::string v = str(t); if (ARG(0) <= v.size()) v.replace(ARG(0), ARG(1), cs(ARG(2))); set<char>(t, v); }) FN(rep_s, 3, { std::string v = str(t); if (ARG(0) <= v.size()) v.replace(ARG(0), ARG(1), str(ARG(2))); set<char>(t, v); })
FN(ins_s, 2, { std::string v = str(t); if (ARG(0) <= v.size()) v.insert(ARG(0), str(ARG(1))); set<char>(t, v); }) FN(erase, 2, { std::string v = str(t); if (ARG(0) <= v.size()) v.erase(ARG(0), ARG(1)); set<char>(t, v); })
FN(swap_, 1, { uint32_t o = ARG(0); char b[24]; memcpy(b, G(t + 4), 24); memcpy(G(t + 4), G(o + 4), 24); memcpy(G(o + 4), b, 24); })
F(erase_it) { uint32_t t = SELF, r = ARG(0), b = ptr<char>(t), a = ARG(2) - b, e = ARG(4) - b; std::string v = str(t); if (a <= v.size() && e >= a) v.erase(a, e - a); set<char>(t, v); sto<uint32_t>(r, t); sto<uint32_t>(r + 4, ptr<char>(t) + a); RET(5, r); }
F(substr) { uint32_t r = ARG(0); make(r, sub(SELF, ARG(1), ARG(2))); RET(3, r); }
#define FD(name, m) F(name) { RET(3, str(SELF).m(cs(ARG(0)), (size_t)(ARG(1) == ~0u ? ~0ull : ARG(1)), (size_t)ARG(2))); }
FD(find, find) FD(rfind, rfind) FD(ffo, find_first_of) FD(flo, find_last_of) FD(ffno, find_first_not_of)
F(cmp_) { int c = sub(SELF, ARG(0), ARG(1)).compare(std::string(cs(ARG(2)), ARG(3))); RET(4, c < 0 ? -1 : c > 0); }
template <class C> static void beg(Cpu& s) { uint32_t r = ARG(0); sto<uint32_t>(r, SELF); sto<uint32_t>(r + 4, ptr<C>(SELF)); RET(1, r); }
template <class C> static void end(Cpu& s) { uint32_t r = ARG(0); sto<uint32_t>(r, SELF); sto<uint32_t>(r + 4, ptr<C>(SELF) + len(SELF) * sizeof(C)); RET(1, r); }
F(eq_ss) { CRET(str(ARG(0)) == str(ARG(1))); } F(ne_ss) { CRET(str(ARG(0)) != str(ARG(1))); } F(lt_ss) { CRET(str(ARG(0)) < str(ARG(1))); }
F(eq_sp) { CRET(str(ARG(0)) == cs(ARG(1))); } F(ne_sp) { CRET(str(ARG(0)) != cs(ARG(1))); } F(eq_ps) { CRET(str(ARG(1)) == cs(ARG(0))); }
F(pl_sp) { make(ARG(0), str(ARG(1)) + cs(ARG(2))); CRET(ARG(0)); } F(pl_ss) { make(ARG(0), str(ARG(1)) + str(ARG(2))); CRET(ARG(0)); }
F(pl_ps) { make(ARG(0), cs(ARG(1)) + str(ARG(2))); CRET(ARG(0)); } F(pl_sc) { make(ARG(0), str(ARG(1)) + (char)ARG(2)); CRET(ARG(0)); }
static std::u16string w(uint32_t p) { std::u16string v; while (uint16_t c = ld<uint16_t>(p)) v += c, p += 2; return v; }
FN(wdtor, 0, tidy<char16_t>(t)) FN(wctor, 0, init<char16_t>(t)) FN(wctor_p, 1, { init<char16_t>(t); set<char16_t>(t, w(ARG(0))); }) FN(was_p, 1, set<char16_t>(t, w(ARG(0))))
F(al_ctor) { RET(0, SELF); } F(al_max) { RET(0, -1); } F(al_get) { RET(1, g_alloc(ARG(0))); } F(al_put) { g_free(ARG(0)); RET(2, 0); } F(al_make) { sto<uint8_t>(ARG(0), ld<uint8_t>(ARG(1))); RET(2, 0); } F(al_kill) { RET(1, 0); }
F(tr_cmp) { int c = memcmp(cs(ARG(0)), cs(ARG(1)), ARG(2)); CRET(c < 0 ? -1 : c > 0); } F(tr_as) { sto<uint8_t>(ARG(0), ld<uint8_t>(ARG(1))); CRET(0); } F(tr_len) { CRET(strlen(cs(ARG(0)))); }
F(range) { rt_die(s, "std::string position out of range"); } F(toolong) { rt_die(s, "std::string too long"); } F(thr) { rt_die(s, "std::_Throw"); }
static const Import T[] = {
    {"msvcp80!?\?1?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE@XZ", dtor},
    {"msvcp80!?\?0?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE@XZ", ctor},
    {"msvcp80!?\?0?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE@PBD@Z", ctor_p},
    {"msvcp80!?\?0?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE@ABV01@@Z", ctor_s},
    {"msvcp80!?\?4?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV01@ABV01@@Z", as_s},
    {"msvcp80!?\?4?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV01@PBD@Z", as_p},
    {"msvcp80!?\?4?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV01@D@Z", as_c},
    {"msvcp80!?assign@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@PBD@Z", as_p},
    {"msvcp80!?assign@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@V?$_String_const_iterator@DU?$char_traits@D@std@@V?$allocator@D@2@@2@0@Z", as_it},
    {"msvcp80!?\?Y?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV01@PBD@Z", ap_p},
    {"msvcp80!?\?Y?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV01@ABV01@@Z", ap_s},
    {"msvcp80!?\?Y?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV01@D@Z", ap_c},
    {"msvcp80!?append@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@PBD@Z", ap_p},
    {"msvcp80!?append@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@PBDI@Z", ap_pn},
    {"msvcp80!?append@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@ID@Z", ap_nc},
    {"msvcp80!?append@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@ABV12@@Z", ap_s},
    {"msvcp80!?push_back@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEXD@Z", ap_c},
    {"msvcp80!?clear@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEXXZ", clear},
    {"msvcp80!?_Tidy@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@IAEX_NI@Z", tidy_},
    {"msvcp80!?reserve@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEXI@Z", reserve},
    {"msvcp80!?resize@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEXI@Z", resize},
    {"msvcp80!?replace@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@IIPBD@Z", rep_p},
    {"msvcp80!?replace@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@IIABV12@@Z", rep_s},
    {"msvcp80!?insert@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@IABV12@@Z", ins_s},
    {"msvcp80!?erase@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@II@Z", erase},
    {"msvcp80!?erase@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE?AV?$_String_iterator@DU?$char_traits@D@std@@V?$allocator@D@2@@2@V32@0@Z", erase_it},
    {"msvcp80!?swap@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEXAAV12@@Z", swap_},
    {"msvcp80!?substr@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBE?AV12@II@Z", substr},
    {"msvcp80!?find@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEIPBDII@Z", find},
    {"msvcp80!?rfind@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEIPBDII@Z", rfind},
    {"msvcp80!?find_first_of@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEIPBDII@Z", ffo},
    {"msvcp80!?find_last_of@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEIPBDII@Z", flo},
    {"msvcp80!?find_first_not_of@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEIPBDII@Z", ffno},
    {"msvcp80!?compare@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEHIIPBDI@Z", cmp_},
    {"msvcp80!?begin@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBE?AV?$_String_const_iterator@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ", beg<char>},
    {"msvcp80!?end@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBE?AV?$_String_const_iterator@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ", end<char>},
    {"msvcp80!?begin@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE?AV?$_String_iterator@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ", beg<char>},
    {"msvcp80!?end@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE?AV?$_String_iterator@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ", end<char>},
    {"msvcp80!?\?$?8DU?$char_traits@D@std@@V?$allocator@D@1@@std@@YA_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@0@0@Z", eq_ss},
    {"msvcp80!?\?$?9DU?$char_traits@D@std@@V?$allocator@D@1@@std@@YA_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@0@0@Z", ne_ss},
    {"msvcp80!?\?$?MDU?$char_traits@D@std@@V?$allocator@D@1@@std@@YA_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@0@0@Z", lt_ss},
    {"msvcp80!?\?$?8DU?$char_traits@D@std@@V?$allocator@D@1@@std@@YA_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@0@PBD@Z", eq_sp},
    {"msvcp80!?\?$?9DU?$char_traits@D@std@@V?$allocator@D@1@@std@@YA_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@0@PBD@Z", ne_sp},
    {"msvcp80!?\?$?8DU?$char_traits@D@std@@V?$allocator@D@1@@std@@YA_NPBDABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@0@@Z", eq_ps},
    {"msvcp80!?\?$?HDU?$char_traits@D@std@@V?$allocator@D@1@@std@@YA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@0@ABV10@PBD@Z", pl_sp},
    {"msvcp80!?\?$?HDU?$char_traits@D@std@@V?$allocator@D@1@@std@@YA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@0@ABV10@0@Z", pl_ss},
    {"msvcp80!?\?$?HDU?$char_traits@D@std@@V?$allocator@D@1@@std@@YA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@0@PBDABV10@@Z", pl_ps},
    {"msvcp80!?\?$?HDU?$char_traits@D@std@@V?$allocator@D@1@@std@@YA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@0@ABV10@D@Z", pl_sc},
    {"msvcp80!?\?1?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAE@XZ", wdtor},
    {"msvcp80!?\?0?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAE@XZ", wctor},
    {"msvcp80!?\?0?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAE@PB_W@Z", wctor_p},
    {"msvcp80!?\?4?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAEAAV01@PB_W@Z", was_p},
    {"msvcp80!?begin@?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAE?AV?$_String_iterator@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@XZ", beg<char16_t>},
    {"msvcp80!?end@?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAE?AV?$_String_iterator@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@XZ", end<char16_t>},
    {"msvcp80!?\?0?$allocator@D@std@@QAE@XZ", al_ctor},
    {"msvcp80!?max_size@?$allocator@D@std@@QBEIXZ", al_max},
    {"msvcp80!?allocate@?$allocator@D@std@@QAEPADI@Z", al_get},
    {"msvcp80!?deallocate@?$allocator@D@std@@QAEXPADI@Z", al_put},
    {"msvcp80!?construct@?$allocator@D@std@@QAEXPADABD@Z", al_make},
    {"msvcp80!?destroy@?$allocator@D@std@@QAEXPAD@Z", al_kill},
    {"msvcp80!?compare@?$char_traits@D@std@@SAHPBD0I@Z", tr_cmp},
    {"msvcp80!?assign@?$char_traits@D@std@@SAXAADABD@Z", tr_as},
    {"msvcp80!?length@?$char_traits@D@std@@SAIPBD@Z", tr_len},
    {"msvcp80!?_Xran@_String_base@std@@SAXXZ", range},
    {"msvcp80!?_Xlen@_String_base@std@@SAXXZ", toolong},
    {"msvcp80!?_Throw@std@@YAXABVexception@stdext@@@Z", thr},
};
IMPORTS(T)
