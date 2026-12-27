// The one window, its messages, and the raw state of keyboard and mouse.
#pragma once
#include <stdint.h>
#include <string>
struct WinMsg { uint32_t msg, w, l; };
struct InputState { uint8_t key[256]; int32_t mx, my, wheel; uint8_t button[8]; };   // key: by DirectInput code; mouse: movement since the last take
bool win_create(const char* title, uint32_t w, uint32_t h);
bool win_poll(WinMsg& m, bool remove);
void* win_handle();                                             // SDL_Window*, or null
void win_keys(uint8_t key[256]);
std::string win_shot();                                         // a screenshot name asked for by the test commands, or empty
void win_mouse(InputState& s);                                  // takes the movement
