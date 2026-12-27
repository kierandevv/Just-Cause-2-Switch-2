// Runtime shared by the platform layer: guest memory, imports, threads, logging.
#pragma once
#include "cpu.h"
#include <atomic>
#include <functional>
#include <string>
#include <stdarg.h>

#define ARG(i) ld<uint32_t>(s.esp + 4 + 4 * (i))
#define ARGD(i) ld<double>(s.esp + 4 + 4 * (i))
#define RET(n, v) do { uint32_t r_ = (uint32_t)(v); s.eax = r_; s.esp += 4 + 4 * (n); return; } while (0)    // stdcall, n argument words
#define CRET(v) RET(0, v)                                                                                    // cdecl

struct Import { const char* name; Fn fn; };         // "dll!name"; tables are registered by static constructors
void rt_imports(const Import* t, int n);
#define IMPORTS(T) __attribute__((constructor)) static void T##_reg() { rt_imports(T, sizeof T / sizeof *T); }

struct Thread { Cpu cpu; uint32_t tid, last_error, tls[1088], stack_lo, errno_ptr; std::atomic<uint32_t> in, was; };      // in, was: the import it is in and the one before, for the recorder
extern thread_local Thread* self;
Thread* rt_new_thread(uint32_t stack);
void rt_thread(std::function<void()> f);            // a host thread that may touch guest memory
void rt_gpu_time(double ms);                        // how long the GPU took for a frame of play: decides the size to draw at
void rt_first_picture();
void rt_mark(const char* what, uint32_t n = 0);     // where a thread of the runtime is, for the recorder; `what` is a literal
void rt_alive();                                    // a picture was shown; without one for long the log tells what the threads do
bool rt_loading();                                  // the game has read a file in the last quarter of a second
extern std::atomic<int> rt_writing;                 // files open for writing: a save may be under way
uint32_t rt_call(Cpu& s, uint32_t fn, std::initializer_list<uint32_t> args, bool cdecl_ = false);   // call guest code from the host

uint32_t g_alloc(uint32_t n, uint32_t align = 16);  // guest heap
void g_free(uint32_t p);
uint32_t g_size(uint32_t p);
uint32_t g_str(const std::string& v);
uint32_t g_wstr(const std::string& v);
AI char* cs(uint32_t a) { return (char*)G(a); }
std::string rt_wide(uint32_t a, int n = -1);        // UTF-16 -> UTF-8
std::string rt_format(const char* f, uint32_t va, bool wide = false);
// Guest path -> host path. The game folder is only read; anything written goes to the user folder, which wins on reads.
std::string rt_path(const std::string& guest, bool write);
std::string rt_game_path(const std::string& guest);            // the same, but only in the game folder
extern std::string rt_game, rt_user;
void rt_log(const char* f, ...) __attribute__((format(printf, 1, 2)));
void rt_where();                                                // logs the chain of recompiled functions that led here
[[noreturn]] void rt_die(Cpu& s, const char* why);
