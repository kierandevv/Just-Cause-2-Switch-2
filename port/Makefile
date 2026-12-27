FLAGS = -std=gnu++20 -O2 -g0 -w -fno-math-errno -fno-trapping-math -fno-strict-aliasing -ffp-contract=off -march=x86-64-v2 -Iport/runtime
GEN = $(patsubst out/recomp/%.cpp,$(B)/%.o,$(wildcard out/recomp/r_*.cpp))
RT = $(patsubst port/runtime/%.cpp,$(B)/rt_%.o,$(wildcard port/runtime/*.cpp))
ifdef SWITCH                                               # tools/build_switch.sh
KEEP = -ffixed-x28                                         # the register of the game's memory (cpu.h), also in files that do not include that
DKP ?= C:/devkitPro
CXX = $(DKP)/devkitA64/bin/aarch64-none-elf-g++
EXE = .elf
ARCH = -mcpu=cortex-a78c+crypto -mtp=soft -fPIE
FLAGS := $(filter-out -march=%,$(FLAGS)) $(ARCH) -fsigned-char -mno-outline-atomics -ffunction-sections -fdata-sections -D__SWITCH__ -D__SWITCH2__ -D_GNU_SOURCE \
  -I$(DKP)/portlibs/switch2/include -I$(DKP)/libounce/include -Ibuild/include
LIBS = -specs=$(DKP)/libounce/switch.specs $(ARCH) -Wl,--gc-sections,--wrap=abort,--wrap=svcBreak,--wrap=pthread_create -L$(DKP)/portlibs/switch2/lib -L$(DKP)/libounce/lib -L$(DKP)/portlibs/switch/lib -lvulkan -ldrm_nouveau -lz -lnx -lm
else ifeq ($(OS),Windows_NT)
CXX = g++
EXE = .exe
FLAGS += -D_FILE_OFFSET_BITS=64 -D_POSIX_THREAD_SAFE_FUNCTIONS=200112L
# the program itself must stay out of the guest window (4-8 GB); recompiled code nests deeply
LIBS = -static -Wl,--image-base,0x7ff600000000 -Wl,--stack,67108864 $(shell pkg-config --static --libs sdl3) -mconsole -lwinmm -lsynchronization
else ifdef ARM                                             # ARM64 Linux, run with qemu-aarch64: tests what the Switch 2 version shares
KEEP = -ffixed-x28
CXX = aarch64-linux-gnu-g++
FLAGS := $(filter-out -march=%,$(FLAGS)) -mcpu=cortex-a78c -fsigned-char -mno-outline-atomics -Ibuild/include_linux
LIBS = -lpthread -ldl
else
CXX = g++
FLAGS += -Ibuild/include_linux
LIBS = -lpthread -ldl
endif

ifdef SWITCH
RT += $(B)/exception.o
endif
$(B)/jc2$(EXE): $(GEN) $(RT)
	$(CXX) $(SAN) -o $@ $^ $(LIBS)                             # SAN=-fsanitize=thread finds races in the runtime
$(B)/exception.o: port/switch/exception.S
	$(CXX) $(ARCH) -c $< -o $@
gen: $(GEN)
rt: $(RT)
$(B)/lift_test$(EXE): port/tests/lift_test.cpp out/test/ops.inc port/runtime/os.cpp $(wildcard port/runtime/*.h)
	$(CXX) $(FLAGS) -Iout/test -o $@ port/tests/lift_test.cpp port/runtime/os.cpp $(LIBS)
$(B)/lift_%$(EXE): port/tests/lift_test.cpp out/test_%/ops.inc port/runtime/os.cpp $(wildcard port/runtime/*.h)
	$(CXX) $(FLAGS) -Iout/test_$* -o $@ port/tests/lift_test.cpp port/runtime/os.cpp $(LIBS)
$(B)/r_%.o: out/recomp/r_%.cpp port/runtime/cpu.h
	$(CXX) $(FLAGS) -c $< -o $@
$(B)/rt_%.o: port/runtime/%.cpp $(wildcard port/runtime/*.h)
	$(CXX) $(FLAGS) $(KEEP) $(SAN) -g -Wall -c $< -o $@
.PHONY: gen rt
