// setjmp inside recompiled code: the host stack has to come back to the calling function together with the guest state.
#pragma once
#include "cpu.h"
struct JmpBuf { void* host[8]; uint32_t ebx, esi, edi, ebp, esp; int top; };
JmpBuf* jc2_setjmp(Cpu& s, uint32_t guest);                    // saves the guest side; esp points at setjmp's arguments
#define SETJMP(s) { JmpBuf* j = jc2_setjmp(s, ld<uint32_t>((s).esp)); (s).eax = __builtin_setjmp(j->host) ? jc2_jumped(s) : 0; }
uint32_t jc2_jumped(Cpu& s);
