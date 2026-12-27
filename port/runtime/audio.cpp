// Sound output: winmm's waveOut calls, which FMOD and Bink fall back to when there is no DirectSound or WASAPI, on
// the sound device of plat.h. Without one, sound is consumed by the clock. Also winmm's timers.
#include "rt.h"
#include "plat.h"
#include <atomic>
#include <chrono>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#define F(n) static void n(Cpu& s)
uint32_t rt_proc(const std::string& name);
static uint64_t now_us() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

struct Out {
    uint32_t h, rate, chans, bits, frame, cb, inst, cbtype; uint64_t put = 0, base = 0; bool paused = false, stop = false;
    uint64_t clock = 0;                                       // without a device: when `base` bytes had been played
    std::deque<std::pair<uint32_t, uint64_t>> q;              // headers being played and the stream position where each ends
    uint32_t ring = 0, ring_n = 0, ring_at = 0;               // a looping buffer, which its owner refills just ahead of the position (FMOD)
    std::recursive_mutex m; FILE* dump = nullptr;
    Sound* st = nullptr;
    uint64_t played() {
        if (st) return put - std::min<uint64_t>(put, snd_queued(st));
        return paused || !clock ? base : std::min(put, base + (now_us() - clock) * rate / 1000000 * frame);
    }
};
typedef std::shared_ptr<Out> P;
static void feed(Out& o, uint32_t d, uint32_t n) {
    if (o.st) snd_put(o.st, G(d), n);
    if (o.played() >= o.put) o.base = o.put, o.clock = now_us();                       // the clock restarts after running dry
    if (o.dump) fwrite(G(d), 1, n, o.dump);
    o.put += n;
}
static std::mutex om; static std::map<uint32_t, P> outs; static uint32_t next_h = 0x60000;
static P get(uint32_t h) { std::lock_guard l(om); auto i = outs.find(h); return i == outs.end() ? nullptr : i->second; }

static void notify(Cpu& s, Out& o, uint32_t msg, uint32_t hdr) {
    if (o.cbtype == 0x30000) rt_call(s, o.cb, {o.h, msg, o.inst, hdr, 0});
    else if (o.cbtype == 0x50000) rt_call(s, rt_proc("kernel32!SetEvent"), {o.cb});
}
static void finish(uint32_t hdr) { sto<uint32_t>(hdr + 16, (ld<uint32_t>(hdr + 16) & ~0x10u) | 1); }
static void feeder(P o) {                                     // marks buffers done as they are played and tells the owner
    self = rt_new_thread(0x100000);
    for (;;) {
        std::vector<uint32_t> done; rt_mark("feeding", (uint32_t)o->put);
        { std::lock_guard l(o->m); if (o->stop) return;
          if (o->ring && !o->paused) for (uint32_t step = o->rate / 200 * o->frame; o->put - o->played() < 6 * step;) { uint32_t n = std::min(step, o->ring_n - o->ring_at); feed(*o, o->ring + o->ring_at, n); o->ring_at = (o->ring_at + n) % o->ring_n; }      // 30 ms ahead
          uint64_t p = o->played(); while (!o->q.empty() && o->q.front().second <= p) finish(o->q.front().first), done.push_back(o->q.front().first), o->q.pop_front(); }
        rt_mark("fed", (uint32_t)o->put); for (uint32_t h : done) notify(self->cpu, *o, 0x3bd, h);                       // WOM_DONE
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}
F(waveOutOpen) {
    uint32_t f = ARG(2); auto o = std::make_shared<Out>(); int tag = ld<uint16_t>(f);
    o->chans = ld<uint16_t>(f + 2); o->rate = ld<uint32_t>(f + 4); o->bits = ld<uint16_t>(f + 14); o->frame = o->chans * o->bits / 8; o->cb = ARG(3); o->inst = ARG(4); o->cbtype = ARG(5) & 0x70000;
    bool flt = tag == 3 || (tag == 0xfffe && ld<uint32_t>(f + 24) == 3);
    bool ok = o->chans && o->chans <= 8 && (flt ? o->bits == 32 : o->bits == 8 || o->bits == 16 || o->bits == 32);
    rt_log("waveOutOpen: %u Hz, %u channels, %u bits%s", o->rate, o->chans, o->bits, ok ? "" : " (refused)");
    if (!ok) RET(6, 32);                                      // WAVERR_BADFORMAT
    if (ARG(5) & 1) RET(6, 0);                                // only a query
    if (!getenv("JC2_NOSOUND")) o->st = snd_open(o->rate, o->chans, o->bits, flt, getenv("JC2_HIDDEN")); if (!o->st) rt_log("no sound device: %s", plat_error());        // test runs are silent
    { std::lock_guard l(om); o->h = next_h += 4; outs[o->h] = o; }
    if (getenv("JC2_WAVE")) o->dump = fopen((rt_user + "/audio_" + std::to_string(o->h & 0xffff) + ".raw").c_str(), "wb");   // for checking: what was played
    sto<uint32_t>(ARG(0), o->h); notify(s, *o, 0x3bb, 0); rt_thread([o] { feeder(o); }); RET(6, 0);
}
F(waveOutWrite) {
    P o = get(ARG(0)); if (!o) RET(3, 5); uint32_t h = ARG(1), d = ld<uint32_t>(h), n = ld<uint32_t>(h + 4); std::lock_guard l(o->m);
    sto<uint32_t>(h + 16, (ld<uint32_t>(h + 16) & ~1u) | 0x10);
    if ((ld<uint32_t>(h + 16) & 12) == 12 && ld<uint32_t>(h + 20) > 1) { o->ring = d; o->ring_n = n / o->frame * o->frame; o->ring_at = 0; RET(3, 0); }      // begins and ends a loop
    feed(*o, d, n); o->q.push_back({h, o->put}); RET(3, 0);
}
F(waveOutReset) {
    P o = get(ARG(0)); if (!o) RET(1, 5); std::deque<std::pair<uint32_t, uint64_t>> q;
    { std::lock_guard l(o->m); q.swap(o->q); o->ring = 0; for (auto& h : q) finish(h.first); o->put = o->base = 0; o->clock = 0; o->paused = false;
    if (o->st) snd_clear(o->st), snd_pause(o->st, false);
    }
    for (auto& h : q) notify(s, *o, 0x3bd, h.first); RET(1, 0);
}
F(waveOutClose) {
    P o = get(ARG(0)); if (!o) RET(1, 5);
    { std::lock_guard l(o->m); if (!o->q.empty()) RET(1, 33); o->stop = true;             // WAVERR_STILLPLAYING
    if (o->st) snd_close(o->st), o->st = nullptr;
    if (o->dump) fclose(o->dump), o->dump = nullptr; }
    { std::lock_guard l(om); outs.erase(o->h); } notify(s, *o, 0x3bc, 0); RET(1, 0);
}
template <bool ON> static void hold(Cpu& s) {
    P o = get(ARG(0)); if (!o) RET(1, 5); std::lock_guard l(o->m); if (ON) o->base = o->played(); else o->clock = now_us(); o->paused = ON;
    if (o->st) snd_pause(o->st, ON);
    RET(1, 0);
}
F(waveOutGetPosition) { P o = get(ARG(0)); if (!o) RET(3, 5); std::lock_guard l(o->m); uint32_t t = ARG(1), k = ld<uint32_t>(t); uint64_t b = o->ring ? o->put : o->played(); if (k == 1) b = b / o->frame * 1000 / o->rate; else if (k == 2) b /= o->frame; else sto<uint32_t>(t, 4); sto<uint32_t>(t + 4, b); RET(3, 0); }
F(waveOutPrepareHeader) { sto<uint32_t>(ARG(1) + 16, ld<uint32_t>(ARG(1) + 16) | 2); RET(3, 0); }
F(waveOutUnprepareHeader) { if (ld<uint32_t>(ARG(1) + 16) & 0x10) RET(3, 33); sto<uint32_t>(ARG(1) + 16, ld<uint32_t>(ARG(1) + 16) & ~2u); RET(3, 0); }
F(waveOutSetVolume) {
    if (P o = get(ARG(0)); o && o->st) snd_gain(o->st, (ARG(1) & 0xffff) / 65535.f);
    RET(2, 0);
}
F(waveOutGetDevCapsA) { uint32_t p = ARG(1); uint8_t c[52]{}; c[0] = c[2] = 1; strcpy((char*)c + 8, "Speakers"); uint32_t f = 0xfffff; memcpy(c + 40, &f, 4); c[44] = 2; f = 0x2e; memcpy(c + 48, &f, 4); memcpy(G(p), c, std::min(ARG(2), 52u)); RET(3, 0); }
template <int N, uint32_t V> static void ret(Cpu& s) { RET(N, V); }

// ---- timers ----
static std::mutex tm_; static std::map<uint32_t, bool> timers; static uint32_t next_t = 16;
F(timeSetEvent) {
    uint32_t ms = std::max(ARG(0), 1u), cb = ARG(2), user = ARG(3), fl = ARG(4), id; { std::lock_guard l(tm_); id = next_t++; timers[id] = true; }
    rt_thread([=] {
        self = rt_new_thread(0x100000); auto at = std::chrono::steady_clock::now();
        do {
            at += std::chrono::milliseconds(ms); std::this_thread::sleep_until(at);
            { std::lock_guard l(tm_); if (!timers.count(id)) return; }
            if (fl & 0x30) rt_call(self->cpu, rt_proc("kernel32!SetEvent"), {cb}); else rt_call(self->cpu, cb, {id, 0, user, 0, 0});
        } while (fl & 1);
        std::lock_guard l(tm_); timers.erase(id);
    }); RET(5, id);
}
F(timeKillEvent) { std::lock_guard l(tm_); RET(1, timers.erase(ARG(0)) ? 0 : 97); }
// The game asks FMOD for its devices before anything else. FMOD would look for WASAPI and DirectSound only, so choose waveOut first.
uint32_t rt_export(const std::string& name);
F(getNumDrivers) {
    static uint32_t chosen; uint32_t sys = ARG(0), p = ARG(1);
    if (chosen != sys) { chosen = sys; uint32_t r = rt_call(s, rt_export("fmodex!?setOutput@System@FMOD@@QAG?AW4FMOD_RESULT@@W4FMOD_OUTPUTTYPE@@@Z"), {sys, 7}); if (r) rt_log("FMOD: waveOut refused (%u)", r); }
    uint32_t r = rt_call(s, rt_export("fmodex!?getNumDrivers@System@FMOD@@QAG?AW4FMOD_RESULT@@PAH@Z"), {sys, p}); rt_log("FMOD: %u sound devices", ld<uint32_t>(p)); RET(2, r);
}
#define N(n) {"winmm!" #n, n}
#define NO(n, a) {"winmm!" #n, ret<a, 2>}
#define ACM(n, a) {"msacm32!" #n, ret<a, 1>}
static const Import T[] = {
    {"wrap:fmodex!?getNumDrivers@System@FMOD@@QAG?AW4FMOD_RESULT@@PAH@Z", getNumDrivers},
    N(waveOutOpen), N(waveOutWrite), N(waveOutReset), N(waveOutClose), N(waveOutGetPosition), N(waveOutPrepareHeader), N(waveOutUnprepareHeader), N(waveOutSetVolume), N(waveOutGetDevCapsA), {"winmm!waveOutGetNumDevs", ret<0, 1>}, {"winmm!waveOutPause", hold<true>}, {"winmm!waveOutRestart", hold<false>},
    N(timeSetEvent), N(timeKillEvent), {"winmm!mciSendCommandA", ret<4, 257>},
    {"winmm!waveInGetNumDevs", ret<0, 0>}, NO(waveInAddBuffer, 3), NO(waveInClose, 1), NO(waveInGetDevCapsA, 3), NO(waveInOpen, 6), NO(waveInPrepareHeader, 3), NO(waveInReset, 1), NO(waveInStart, 1), NO(waveInUnprepareHeader, 3),
    ACM(acmFormatSuggest, 5), ACM(acmStreamConvert, 3), ACM(acmStreamOpen, 8), ACM(acmStreamPrepareHeader, 3), ACM(acmStreamSize, 4), ACM(acmStreamUnprepareHeader, 3),
};
IMPORTS(T)
