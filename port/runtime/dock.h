// The game's graphics options for the console's two modes: dock.cpp sets them in the game, main.cpp knows them and the sizes.
#pragma once
#include <string>
struct Cpu;
void dock_args(uint32_t from);                               // the game turns a text into a number; from: where in the game
void dock_step(Cpu& s);                                      // the game has no more window messages: carries out a change that waits
void dock_tell();

// implemented in main.cpp
void rt_docked(bool on);
bool dock_waits();
std::string dock_take(int& w, int& h);                       // the options and the size for the mode the console is in now; 0: the options name no size
std::string dock_options(int mode);
std::string dock_now();
int dock_samples(int mode);                                  // edge smoothing in that mode; 0: its options do not say
