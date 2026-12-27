// The PC side of plat.h, on SDL3. Without SDL (the Linux compile check) there is no window and no sound.
#include "plat.h"
#include <algorithm>
#include <chrono>
#include <stdlib.h>
#ifdef __SWITCH2__
#elif __has_include(<SDL3/SDL_vulkan.h>)
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
static SDL_Window* win; static SDL_Gamepad* gp; static Pad pad;
static uint8_t dik(SDL_Scancode c) {                            // DirectInput codes are the PC keyboard's own (set 1) codes
    static const struct { uint8_t sdl, dik; } T[] = {
        {4, 0x1e}, {5, 0x30}, {6, 0x2e}, {7, 0x20}, {8, 0x12}, {9, 0x21}, {10, 0x22}, {11, 0x23}, {12, 0x17}, {13, 0x24}, {14, 0x25}, {15, 0x26}, {16, 0x32}, {17, 0x31}, {18, 0x18}, {19, 0x19}, {20, 0x10}, {21, 0x13}, {22, 0x1f}, {23, 0x14}, {24, 0x16}, {25, 0x2f}, {26, 0x11}, {27, 0x2d}, {28, 0x15}, {29, 0x2c},
        {30, 2}, {31, 3}, {32, 4}, {33, 5}, {34, 6}, {35, 7}, {36, 8}, {37, 9}, {38, 10}, {39, 11}, {40, 0x1c}, {41, 1}, {42, 0x0e}, {43, 0x0f}, {44, 0x39}, {45, 0x0c}, {46, 0x0d}, {47, 0x1a}, {48, 0x1b}, {49, 0x2b}, {51, 0x27}, {52, 0x28}, {53, 0x29}, {54, 0x33}, {55, 0x34}, {56, 0x35}, {57, 0x3a},
        {58, 0x3b}, {59, 0x3c}, {60, 0x3d}, {61, 0x3e}, {62, 0x3f}, {63, 0x40}, {64, 0x41}, {65, 0x42}, {66, 0x43}, {67, 0x44}, {68, 0x57}, {69, 0x58}, {70, 0xb7}, {71, 0x46}, {72, 0xc5}, {73, 0xd2}, {74, 0xc7}, {75, 0xc9}, {76, 0xd3}, {77, 0xcf}, {78, 0xd1}, {79, 0xcd}, {80, 0xcb}, {81, 0xd0}, {82, 0xc8},
        {83, 0x45}, {84, 0xb5}, {85, 0x37}, {86, 0x4a}, {87, 0x4e}, {88, 0x9c}, {89, 0x4f}, {90, 0x50}, {91, 0x51}, {92, 0x4b}, {93, 0x4c}, {94, 0x4d}, {95, 0x47}, {96, 0x48}, {97, 0x49}, {98, 0x52}, {99, 0x53}, {100, 0x56},
        {224, 0x1d}, {225, 0x2a}, {226, 0x38}, {227, 0xdb}, {228, 0x9d}, {229, 0x36}, {230, 0xb8}, {231, 0xdc}};
    for (auto& t : T) if (t.sdl == c) return t.dik;
    return 0;
}
uint8_t plat_key(const char* name) { return dik(SDL_GetScancodeFromName(name)); }
std::string plat_key_name(uint8_t d) { for (int c = 4; c < 232; c++) if (dik((SDL_Scancode)c) == d) return SDL_GetScancodeName((SDL_Scancode)c); return ""; }
uint64_t plat_ms() { return SDL_GetTicks(); }
const char* plat_error() { return SDL_GetError(); }
bool plat_open(const char* title, uint32_t w, uint32_t h, bool hidden) {
    return SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD) && (win = SDL_CreateWindow(title, w, h, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | (hidden ? SDL_WINDOW_HIDDEN : 0)));
}
static const struct { uint16_t bit; SDL_GamepadButton sdl; } PAD[] = {{1, SDL_GAMEPAD_BUTTON_DPAD_UP}, {2, SDL_GAMEPAD_BUTTON_DPAD_DOWN}, {4, SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {8, SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    {16, SDL_GAMEPAD_BUTTON_START}, {32, SDL_GAMEPAD_BUTTON_BACK}, {64, SDL_GAMEPAD_BUTTON_LEFT_STICK}, {128, SDL_GAMEPAD_BUTTON_RIGHT_STICK}, {256, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {512, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    {0x1000, SDL_GAMEPAD_BUTTON_SOUTH}, {0x2000, SDL_GAMEPAD_BUTTON_EAST}, {0x4000, SDL_GAMEPAD_BUTTON_WEST}, {0x8000, SDL_GAMEPAD_BUTTON_NORTH}};
static void pad_event(const SDL_Event& e) {
    if (e.type == SDL_EVENT_GAMEPAD_ADDED && !gp && (gp = SDL_OpenGamepad(e.gdevice.which))) win_pad(pad = {}, true);
    if (e.type == SDL_EVENT_GAMEPAD_REMOVED && gp && e.gdevice.which == SDL_GetGamepadID(gp)) SDL_CloseGamepad(gp), gp = nullptr, win_pad(pad = {}, false);
    if (!gp) return;
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) for (auto& p : PAD) if (p.sdl == e.gbutton.button) pad.buttons = e.gbutton.down ? pad.buttons | p.bit : pad.buttons & ~p.bit, win_pad(pad, true);
    if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
        int v = e.gaxis.value; int16_t down = (int16_t)std::min(32767, -v);
        switch (e.gaxis.axis) {
        case SDL_GAMEPAD_AXIS_LEFTX: pad.lx = v; break; case SDL_GAMEPAD_AXIS_LEFTY: pad.ly = down; break; case SDL_GAMEPAD_AXIS_RIGHTX: pad.rx = v; break; case SDL_GAMEPAD_AXIS_RIGHTY: pad.ry = down; break;
        case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: pad.lt = v >> 7; break; case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: pad.rt = v >> 7; break;
        }
        win_pad(pad, true);
    }
}
void plat_rumble(uint16_t low, uint16_t high) { if (gp) SDL_RumbleGamepad(gp, low, high, 5000); }
void plat_pump() {
    SDL_Event e;
    while (win && SDL_PollEvent(&e)) {
        pad_event(e);
        switch (e.type) {
        case SDL_EVENT_QUIT: case SDL_EVENT_WINDOW_CLOSE_REQUESTED: win_message(0x10, 0, 0); break;                    // WM_CLOSE
        case SDL_EVENT_WINDOW_FOCUS_GAINED: win_message(0x1c, 1, 0); win_message(6, 1, 0); win_message(7, 0, 0); break;
        case SDL_EVENT_WINDOW_FOCUS_LOST: win_release(); break;                       // the game keeps running
        case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: win_key(dik(e.key.scancode), e.key.down); break;
        case SDL_EVENT_MOUSE_MOTION: win_move((int)e.motion.xrel, (int)e.motion.yrel, 0); break;
        case SDL_EVENT_MOUSE_WHEEL: win_move(0, 0, (int)(e.wheel.y * 120)); break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: { static const uint8_t to[6] = {0, 0, 2, 1, 3, 4}; if (e.button.button < 6) win_button(to[e.button.button], e.button.down); break; }
        }
    }
}
struct Sound { SDL_AudioStream* st; };
Sound* snd_open(uint32_t rate, uint32_t chans, uint32_t bits, bool flt, bool silent) {
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512"); if (silent) SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    SDL_AudioSpec sp{flt ? SDL_AUDIO_F32LE : bits == 8 ? SDL_AUDIO_U8 : bits == 16 ? SDL_AUDIO_S16LE : SDL_AUDIO_S32LE, (int)chans, (int)rate};
    SDL_AudioStream* st = SDL_InitSubSystem(SDL_INIT_AUDIO) ? SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &sp, nullptr, nullptr) : nullptr;
    return st ? SDL_ResumeAudioStreamDevice(st), new Sound{st} : nullptr;
}
void snd_put(Sound* s, const void* d, uint32_t n) { SDL_PutAudioStreamData(s->st, d, n); }
uint64_t snd_queued(Sound* s) { return SDL_GetAudioStreamQueued(s->st); }
void snd_clear(Sound* s) { SDL_ClearAudioStream(s->st); }
void snd_pause(Sound* s, bool on) { on ? SDL_PauseAudioStreamDevice(s->st) : SDL_ResumeAudioStreamDevice(s->st); }
void snd_gain(Sound* s, float v) { SDL_SetAudioStreamGain(s->st, v); }
void snd_close(Sound* s) { SDL_DestroyAudioStream(s->st); delete s; }
void* plat_vk_loader() { return (void*)SDL_Vulkan_GetVkGetInstanceProcAddr(); }
std::vector<const char*> plat_vk_extensions() { uint32_t n = 0; auto p = SDL_Vulkan_GetInstanceExtensions(&n); return {p, p + n}; }
bool plat_vk_surface(void* inst, void* out) { return SDL_Vulkan_CreateSurface(win, (VkInstance)inst, nullptr, (VkSurfaceKHR*)out); }
void plat_size(uint32_t& w, uint32_t& h) { int a = 0, b = 0; SDL_GetWindowSizeInPixels(win, &a, &b); w = a; h = b; }
void plat_resize(uint32_t w, uint32_t h) { if (win) SDL_SetWindowSize(win, w, h); }
void* win_handle() { return win; }
#else
// Linux without SDL: no sound, and a Vulkan surface that is not on any screen. For tests, also of the ARM code.
#if __has_include(<vulkan/vulkan.h>)
#include <dlfcn.h>
#include <vulkan/vulkan.h>
static void* loader() { static void* m = dlopen("libvulkan.so.1", RTLD_NOW); return m ? dlsym(m, "vkGetInstanceProcAddr") : nullptr; }
void* plat_vk_loader() { return loader(); }
std::vector<const char*> plat_vk_extensions() { return {"VK_KHR_surface", "VK_EXT_headless_surface"}; }
bool plat_vk_surface(void* inst, void* out) {
    auto f = (PFN_vkCreateHeadlessSurfaceEXT)((PFN_vkGetInstanceProcAddr)loader())((VkInstance)inst, "vkCreateHeadlessSurfaceEXT");
    VkHeadlessSurfaceCreateInfoEXT i{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT}; return !getenv("JC2_HEADLESS") || (f && !f((VkInstance)inst, &i, nullptr, (VkSurfaceKHR*)out));
}
bool plat_open(const char*, uint32_t, uint32_t, bool) { return loader(); }
#else
void* plat_vk_loader() { return nullptr; }
std::vector<const char*> plat_vk_extensions() { return {}; }
bool plat_vk_surface(void*, void*) { return false; }
bool plat_open(const char*, uint32_t, uint32_t, bool) { return false; }
#endif
void plat_pump() {}
uint64_t plat_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
uint8_t plat_key(const char*) { return 0; }
std::string plat_key_name(uint8_t) { return ""; }
void plat_rumble(uint16_t, uint16_t) {}
Sound* snd_open(uint32_t, uint32_t, uint32_t, bool, bool) { return nullptr; }
void snd_put(Sound*, const void*, uint32_t) {}
uint64_t snd_queued(Sound*) { return 0; }
void snd_clear(Sound*) {}
void snd_pause(Sound*, bool) {}
void snd_gain(Sound*, float) {}
void snd_close(Sound*) {}
void plat_size(uint32_t& w, uint32_t& h) { w = 1280; h = 720; }
void plat_resize(uint32_t, uint32_t) {}
const char* plat_error() { return "no Vulkan loader"; }
void* win_handle() { static int x; return &x; }
#endif
#ifndef __SWITCH2__
bool plat_docked() { const char* e = getenv("JC2_DOCKED"); return e && atoi(e); }      // for testing
#endif
