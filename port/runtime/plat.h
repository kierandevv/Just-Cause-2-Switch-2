// Window, input devices, sound device and Vulkan surface of the machine: plat_sdl.cpp (PC) or plat_switch.cpp (Switch 2).
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
struct Pad { uint16_t buttons; uint8_t lt, rt; int16_t lx, ly, rx, ry; };                 // as XINPUT_GAMEPAD

bool plat_open(const char* title, uint32_t w, uint32_t h, bool hidden);
void plat_pump();                                            // on the thread that opened it; reports through the win_ functions below
uint64_t plat_ms();
uint8_t plat_key(const char* name);                          // DirectInput code of a key, 0: unknown
std::string plat_key_name(uint8_t dik);
void plat_rumble(uint16_t low, uint16_t high);

// implemented in window.cpp
void win_message(uint32_t msg, uint32_t w, uint32_t l);
void win_key(uint8_t dik, bool on);
void win_button(int b, bool on);
void win_move(int x, int y, int z);
void win_release();                                          // the window lost the keyboard
void win_pad(const Pad& p, bool present);

// implemented in look.cpp: turning the camera by an exact angle (motion sensor, Joy-Con 2 mouse) instead of by a stick's speed
enum { PLAY_NO, PLAY_FREE, PLAY_AIM };                       // menu, map, film or loading; in play; in play and aiming
int win_play();                                              // which of these the game is in now; any thread
void win_look(float yaw, float pitch);                       // degrees to turn, right and up positive; adds up until the game takes it; any thread

// Sound: a queue of samples that plays by itself. bits: 8, 16 or 32; flt: 32-bit float samples
struct Sound;
Sound* snd_open(uint32_t rate, uint32_t chans, uint32_t bits, bool flt, bool silent);      // null: no device
void snd_put(Sound* s, const void* d, uint32_t n);
uint64_t snd_queued(Sound* s);                               // bytes not played yet
void snd_clear(Sound* s);
void snd_pause(Sound* s, bool on);
void snd_gain(Sound* s, float v);
void snd_close(Sound* s);

// Vulkan (handles as in vulkan.h, kept out of this header)
void* plat_vk_loader();                                      // vkGetInstanceProcAddr, null: none
std::vector<const char*> plat_vk_extensions();
bool plat_vk_surface(void* instance, void* surface_out);
void plat_size(uint32_t& w, uint32_t& h);                    // size of the picture on screen in pixels
void plat_resize(uint32_t w, uint32_t h);                    // the game asks for a window size
const char* plat_error();
bool plat_docked();                                          // Switch 2 in its dock
