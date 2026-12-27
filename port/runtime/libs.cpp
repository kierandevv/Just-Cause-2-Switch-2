// Libraries the game links to besides the C runtime and KERNEL32. CUDA reports no device (as on a non-NVIDIA PC), the
// registry is empty and there is no network.
#include "rt.h"
#include "d3d10.h"
#include <chrono>
#define F(n) static void n(Cpu& s)
template <int N, uint32_t V> static void ret(Cpu& s) { RET(N, V); }         // stdcall with N argument words, returns V
static const uint32_t NODEV = 38, ERR = 10;                                 // cudaErrorNoDevice, invalid device
F(channel) { uint32_t r = ARG(0); for (int k = 0; k < 5; k++) sto<uint32_t>(r + 4 * k, ARG(1 + k)); RET(6, r); }
F(fatbin) { static uint32_t p = g_alloc(16); RET(1, p); }
// ---- the rest of user32; the window itself is in window.cpp ----
#define W rt_width
#define H rt_height
F(DefWindowProcA) { RET(4, ARG(1) == 0x81); }
F(GetClientRect) { uint32_t v[4] = {0, 0, W, H}; memcpy(G(ARG(1)), v, 16); RET(2, 1); }
F(GetSystemMetrics) { RET(1, ARG(0) == 0 || ARG(0) == 78 ? W : ARG(0) == 1 || ARG(0) == 79 ? H : 0); }
F(GetCursorPos) { sto<uint64_t>(ARG(0), 0); RET(1, 1); }
F(MessageBoxA) { rt_log("message box: %s", cs(ARG(1))); RET(4, 1); } F(MessageBoxW) { rt_log("message box: %s", rt_wide(ARG(1)).c_str()); RET(4, 1); }
F(SystemParametersInfoA) { if (ARG(0) == 48 && ARG(2)) { uint32_t v[4] = {0, 0, W, H}; memcpy(G(ARG(2)), v, 16); } RET(4, 1); }
F(timeGetTime) { RET(0, std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
F(SHGetFolderPathA) { strcpy(cs(ARG(4)), "C:\\JC2\\Documents"); RET(5, 0); } F(SHGetFolderPathW) { const char* p = "C:\\JC2\\Documents"; for (int k = 0; k <= 16; k++) sto<uint16_t>(ARG(4) + 2 * k, p[k]); RET(5, 0); }
F(bswap32) { RET(1, __builtin_bswap32(ARG(0))); } F(bswap16) { RET(1, __builtin_bswap16(ARG(0))); }
F(WSAStartup) { memset(G(ARG(1)), 0, 400); sto<uint32_t>(ARG(1), 0x02020202); RET(2, 0); } F(gethostname) { strcpy(cs(ARG(0)), "jc2"); RET(2, 0); }
// ---- COM: only Windows' Game Explorer, whose parental controls allow the game as on a PC without restrictions ----
uint32_t rt_proc(const std::string& name);
F(CoCreateInstance) {
    static const uint8_t EXPLORER[16] = {0x90, 0xa9, 0x5e, 0x9a, 0x34, 0x30, 0x6f, 0x4d, 0x91, 0x28, 0x01, 0xf3, 0xc6, 0x10, 0x22, 0xbc};
    if (memcmp(G(ARG(0)), EXPLORER, 16)) { rt_log("CoCreateInstance: class %08x not available", ld<uint32_t>(ARG(0))); sto<uint32_t>(ARG(4), 0); RET(5, 0x80040154); }
    static uint32_t o = [] { uint32_t p = g_alloc(48); sto<uint32_t>(p, p + 4); for (int k = 0; k < 7; k++) sto<uint32_t>(p + 4 + 4 * k, rt_proc("ole32!IGameExplorer." + std::to_string(k))); return p; }();
    sto<uint32_t>(ARG(4), o); RET(5, 0);
}
F(VerifyAccess) { sto<uint32_t>(ARG(2), 1); RET(3, 0); }
F(SysAllocString) { if (!ARG(0)) RET(1, 0); uint32_t n = 0; while (ld<uint16_t>(ARG(0) + 2 * n)) n++; uint32_t p = g_alloc(2 * n + 18) ; sto<uint32_t>(p + 12, 2 * n); memcpy(G(p + 16), G(ARG(0)), 2 * n + 2); RET(1, p + 16); }
F(SysFreeString) { if (ARG(0)) g_free(ARG(0) - 16); RET(1, 0); }
F(VariantClear) { uint32_t v = ARG(0); if (ld<uint16_t>(v) == 8 && ld<uint32_t>(v + 8)) g_free(ld<uint32_t>(v + 8) - 16); memset(G(v), 0, 16); RET(1, 0); }
static const Import T[] = {
    {"ole32!IGameExplorer.1", ret<1, 2>}, {"ole32!IGameExplorer.2", ret<1, 1>}, {"ole32!IGameExplorer.6", VerifyAccess},
    {"gdi32!CreateDCA", ret<4, 0>}, {"gdi32!DeleteDC", ret<1, 1>}, {"gdi32!DeleteObject", ret<1, 1>}, {"gdi32!SetDeviceGammaRamp", ret<2, 1>},
    {"oleaut32!#2", SysAllocString}, {"oleaut32!#6", SysFreeString}, {"oleaut32!#9", VariantClear},
#define C(n, a) {"cudart!" #n, ret<a, NODEV>}
    {"cudart!cudaCreateChannelDesc", channel}, {"cudart!__cudaRegisterFatBinary", fatbin}, {"cudart!__cudaRegisterFunction", ret<10, 0>}, {"cudart!__cudaRegisterTexture", ret<7, 0>}, {"cudart!__cudaRegisterVar", ret<8, 0>}, {"cudart!__cudaUnregisterFatBinary", ret<1, 0>},
    C(cudaD3D10GetDevice, 2), C(cudaD3D10SetDirect3DDevice, 1), C(cudaD3D10RegisterResource, 2), C(cudaD3D10UnregisterResource, 1), C(cudaD3D10MapResources, 2), C(cudaD3D10UnmapResources, 2), C(cudaGetLastError, 0), C(cudaGetDeviceProperties, 2), C(cudaMalloc, 2), C(cudaFree, 1), C(cudaMallocHost, 2), C(cudaFreeHost, 1),
    {"cufft!cufftDestroy", ret<1, 1>}, {"cufft!cufftPlan2d", ret<4, 1>}, {"cufft!cufftExecC2R", ret<3, 1>},
    {"advapi32!InitializeSecurityDescriptor", ret<2, 1>}, {"advapi32!SetSecurityDescriptorDacl", ret<4, 1>}, {"advapi32!RegOpenKeyExA", ret<5, 2>}, {"advapi32!RegOpenKeyExW", ret<5, 2>}, {"advapi32!RegQueryValueExA", ret<6, 2>}, {"advapi32!RegQueryValueExW", ret<6, 2>}, {"advapi32!RegCreateKeyExA", ret<9, 5>}, {"advapi32!RegSetValueExA", ret<6, 5>}, {"advapi32!RegCloseKey", ret<1, 0>},
#define U(n) {"user32!" #n, n}
#define UR(n, a, v) {"user32!" #n, ret<a, v>}
    U(DefWindowProcA), U(GetClientRect), U(GetSystemMetrics), U(GetCursorPos), U(MessageBoxA), U(MessageBoxW), U(SystemParametersInfoA),
    UR(LoadIconA, 2, 1), UR(LoadCursorA, 2, 1), UR(AdjustWindowRect, 3, 1), UR(ShowWindow, 2, 1), UR(ShowWindowAsync, 2, 1), UR(SetWindowPos, 7, 1), UR(GetWindowLongA, 2, 0), UR(TranslateMessage, 1, 0), UR(PostQuitMessage, 1, 0),
    UR(GetDC, 1, 1), UR(ReleaseDC, 2, 1), UR(ClientToScreen, 2, 1), UR(ClipCursor, 1, 1), UR(SetCursor, 1, 0), UR(SetCursorPos, 2, 1), UR(ValidateRect, 2, 1), UR(GetKeyState, 1, 0), UR(GetForegroundWindow, 0, 0x10001), UR(IsWindowVisible, 1, 1), UR(OpenDesktopA, 4, 0), UR(EnumDesktopWindows, 3, 0), UR(CloseDesktop, 1, 1), UR(GetSystemMenu, 2, 0), UR(EnableMenuItem, 3, 0), UR(DrawMenuBar, 1, 1),
    {"winmm!timeGetTime", timeGetTime}, {"winmm!timeBeginPeriod", ret<1, 0>}, {"winmm!timeEndPeriod", ret<1, 0>}, {"d3d9!D3DPERF_SetOptions", ret<1, 0>},
    {"shell32!SHGetFolderPathA", SHGetFolderPathA}, {"shell32!SHGetFolderPathW", SHGetFolderPathW}, {"ole32!CoInitialize", ret<1, 0>}, {"ole32!CoUninitialize", ret<0, 0>}, {"ole32!CoCreateInstance", CoCreateInstance},
    {"ws2_32!#115", WSAStartup}, {"ws2_32!#116", ret<0, 0>}, {"ws2_32!#111", ret<0, 10050>}, {"ws2_32!#23", ret<3, ~0u>}, {"ws2_32!#57", gethostname}, {"ws2_32!#52", ret<1, 0>}, {"ws2_32!#8", bswap32}, {"ws2_32!#14", bswap32}, {"ws2_32!#9", bswap16}, {"ws2_32!#15", bswap16},
};
IMPORTS(T)
