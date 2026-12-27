// Direct3D 10 shader bytecode (DXBC, shader model 4) to SPIR-V.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
struct ShaderSig { std::string name; uint32_t index, sysval, type, reg, mask; };    // type: 1 uint, 2 int, 3 float
struct ShaderInfo {
    bool dual = false;                                                             // set before translating: the second output is the blender's second source
    bool pixel = false; uint32_t cb_size[14] = {};                                 // size in 16-byte registers, 0 = not used
    uint8_t srv[128] = {}, samp[16] = {};                                          // resource dimension (D3D10_SB_RESOURCE_DIMENSION), 0 = not used; sampler: 1 used, 2 comparison
    uint8_t srv_type[128] = {};                                                    // what a resource holds: 0 float, 1 int, 2 uint
    std::vector<ShaderSig> in, out;
};
// Constant buffers are in descriptor set 0, resources and samplers in set 1
enum { BIND_CB = 0, BIND_SRV = 14, BIND_SAMP = 142, BIND_STAGE = 160 };            // the pixel shader's bindings start at BIND_STAGE
bool dxbc_to_spirv(const uint8_t* code, size_t size, ShaderInfo& info, std::vector<uint32_t>& spirv, std::string& error);
