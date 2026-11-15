// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// Runs the game's shader programs on the CPU, one vertex at a time (src/gpu/gcn_interp.cpp).
//
// The programs are machine code of the PS4's GPU (AMD GCN). On the console one "wave" of 64
// vertices or pixels runs a program together: scalar registers (s0..s103) are shared by the wave,
// vector registers (v0..v255) have one value per lane, and the EXEC mask says which lanes are
// alive. This interpreter runs a wave of one lane, which makes it short and slow: it is the
// reference the shader translator is checked against, and the source of the first pictures.
namespace Gcn {

enum class RunStatus : u8 {
    Ok,
    UnknownInstruction, // `word` holds the instruction that is not implemented
    BadMemory,          // the program read memory the game has not mapped
    StepLimit,          // it ran longer than any shader of the game should
    NoPosition,         // a vertex program ended without exporting a position
};

struct RunReport {
    RunStatus status = RunStatus::Ok;
    u32 word = 0;   // the offending instruction
    u32 offset = 0; // its distance from the start of the program, in bytes (0 inside a subroutine)
    u32 steps = 0;
};

// Runs a vertex program for one vertex. `user_data` are the 16 user-data registers the game set
// for the vertex stage (they arrive in s0..s15); the program finds everything else through them:
// the subroutine that fetches the vertex's attributes, constant buffers, per-instance data.
// `position` receives the exported clip-space position (x, y, z, w). `parameters`, when given,
// receives the 32 parameters the program hands the pixel program (four numbers each), and
// `parameter_mask` which of them it exported.
RunReport RunVertexProgram(u64 program, const u32 user_data[16], u32 vertex_id, u32 instance_id,
                           float position[4], float (*parameters)[4] = nullptr, u32* parameter_mask = nullptr);

const char* StatusName(RunStatus status);

} // namespace Gcn
