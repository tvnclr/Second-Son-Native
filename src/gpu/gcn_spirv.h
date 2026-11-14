// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <vector>

#include "base/types.h"

// Translates the game's shader programs (machine code of the PS4's GPU) into SPIR-V, the format
// Vulkan takes (src/gpu/gcn_spirv.cpp). The translation keeps the program's own view of the
// world: registers, and memory read through addresses the program computes itself. On the PS4
// the GPU reads the same memory as the CPU; here the graphics card is handed that memory as one
// array of 32-bit words, and a read at address A becomes element (A - base) / 4 of the array.
//
// The interpreter in gcn_interp.cpp runs the same programs on the CPU and is the reference this
// translator is checked against.
namespace Gcn {

// What a translated program expects around it; the renderer provides it.
//   descriptor set 0, binding 0   the memory array (a storage buffer)
//   push constants                ShaderConstants
struct ShaderConstants {
    u32 user_data[16];    // the stage's user-data registers (s0..s15 when the program starts)
    u32 memory_base;      // low 32 bits of the address of the array's first word
    u32 memory_last_word; // index of the array's last word; reads beyond it land on it
};

struct Translation {
    bool ok = false;
    std::string error;      // why not, when ok is false
    std::vector<u32> spirv;
    // The program calls a subroutine whose address it takes from this user-data register pair
    // (the vertex-fetch routine); -1 when it calls none. The translation contains that
    // subroutine: it is only valid while the pair holds `call_target`.
    s32 call_register = -1;
    u64 call_target = 0;
    u32 parameters = 0;     // bit n: the program writes parameter n (output location n)
    u32 instructions = 0;
    u32 blocks = 0;         // 1 = straight-line code
    bool reads_textures = false; // texture reads are not translated yet: they give zero
};

// A vertex program. Outputs: the position (built-in) and one vec4 per parameter written.
// `capture_position` also marks the position for capture into buffer 0 (16 bytes a vertex),
// which is how the result is compared with the interpreter's.
Translation TranslateVertexProgram(u64 program, const u32 user_data[16], bool capture_position);

} // namespace Gcn
