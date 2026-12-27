// The DLC parachutes and thrusters come in crates, like weapons. A save has a place for the one the player wears, but two mistakes in the game
// keep it from working: taking a parachute out of a crate never tells the player object, so that every save held the standard one; and when a save
// is loaded, the parachute is only changed if it is not an animated one, which it always is. After a restart the bought parachute was gone.
// Both are made good here
#include "rt.h"
static const uint32_t KIT_SLOT = 0xebc284, KIT_EVENT = 0x701530, LOADED_SLOT = 0xeb4238, LOADED = 0x7d5260, LOADER = 0x711560;     // two entries in the game's tables of functions, what they held, and where the loader calls the second from
static const uint32_t KIT = 0x674, WORN = 0x2bc, CHARACTER = 0x48, HANDS = 0x484, PARACHUTE = 0xcc;                                // in the player: the parachutes there are, the name (hash) of the one worn as it is saved; then in the character, and in what it carries
uint32_t rt_proc(const std::string& name);
static uint32_t carried(uint32_t player) { uint32_t c = ld<uint32_t>(player + CHARACTER), h = c ? ld<uint32_t>(c + HANDS) : 0; return h ? ld<uint32_t>(h + PARACHUTE) : 0; }
static void kit_event(Cpu& s) {                    // (kit in ecx; event, its data): "parachute03.pickup.execute"
    uint32_t kit = s.ecx, event = ARG(0), player = kit - KIT; jc2_dispatch(s, KIT_EVENT); if (!carried(player)) return;
    for (uint32_t p = ld<uint32_t>(kit + 0x1c), e = ld<uint32_t>(kit + 0x20); p < e; p += 8) {        // pairs: a set of events, the parachute's name
        uint32_t set = ld<uint32_t>(p), name = ld<uint32_t>(p + 4); if (!set) continue;
        for (int k = 0, n = ld<uint8_t>(set) & 63; k < n; k++) if (ld<uint32_t>(set + 4 + 4 * k) == event) { if (ld<uint32_t>(player + WORN) != name) sto<uint32_t>(player + WORN, name), rt_log("parachute: %08x is worn, and will be saved", name); return; }
    }
}
static void loaded(Cpu& s) {                       // (parachute in ecx)
    uint32_t it = s.ecx, w = ld<uint32_t>(0x118fb24), player = w ? ld<uint32_t>(w + 0x3570) : 0;
    if (ld<uint32_t>(s.esp) == LOADER && player && carried(player) == it) {                             // as the game does when one is taken from a crate
        uint32_t name = ld<uint32_t>(player + WORN), entry = (s.esp -= 0x108); auto call = [&](uint32_t fn, uint32_t object, std::initializer_list<uint32_t> args) { s.ecx = object; return rt_call(s, fn, args); };
        call(0x5acfc0, entry, {}); bool found = call(0x507560, player + KIT, {name, entry}) & 0xff;         // an unknown one, of a pack that is no longer there, gives the standard one
        if (found) sto<uint32_t>(entry + 0x104, ld<uint32_t>(player + CHARACTER)), call(0x676860, it, {entry});
        call(0x5097a0, entry, {}); s.esp += 0x108; s.ecx = it; rt_log("parachute: %08x put on again", name);
    }
    jc2_dispatch(s, LOADED);
}
static const Import T[] = {{"parachute!kit_event", kit_event}, {"parachute!loaded", loaded}};
IMPORTS(T)
// Called once, before the game starts. Another program than the one this was made for is left alone
void parachute_start() {
    if (ld<uint32_t>(KIT_SLOT) != KIT_EVENT || ld<uint32_t>(LOADED_SLOT) != LOADED || ld<uint32_t>(0x6cb15e) != KIT_SLOT - 4 || ld<uint32_t>(LOADER - 4) != 0x7184c0 - LOADER)
        return rt_log("parachute: unknown program, bought parachutes are not saved");
    sto<uint32_t>(KIT_SLOT, rt_proc("parachute!kit_event")); sto<uint32_t>(LOADED_SLOT, rt_proc("parachute!loaded"));
}
