// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <map>
#include <memory>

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
    TooLarge,           // a compute run read more of the game's memory than its check holds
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

// What a compute run sees of the game's memory (the compute check, docs/compute-check.md): its
// reads come from a private copy of the game's pages, made one 4 KiB page at a time on first
// read, and its writes go to an overlay. Nothing it does reaches the game.
struct ComputeMemory {
    u64 low = 0, high = 0;    // the range the card sees; reads outside it fail
    size_t most_pages = 4096; // 16 MiB of inputs at most (TooLarge)
    struct Page {
        u32 words[1024];
        u64 read[16];            // a bit per word: the run read it
        u32 first_reader[1024];  // the writer number + 1 of the thread that read it first; 0: none
    };
    std::map<u64, std::unique_ptr<Page>> pages; // by page address
    struct Word {
        u32 value;
        u32 writer;   // the thread that wrote it
        u32 offset;   // the store's distance from the program's start, in bytes
        bool derived; // the value came out of float arithmetic (rounding may differ)
    };
    std::map<u64, Word> written; // the run's writes, by word address
    u32 cross_thread = 0;        // a thread read what another wrote, or wrote what another read
    u64 cross_address = 0;       // the last such word
};

// One compute program and the registers its threads start from.
struct ComputeRun {
    u64 program = 0;
    u32 user_data[16] = {};
    u32 threads[3] = {1, 1, 1};
    u32 group_number_axes = 0;     // bit n: the group's number along axis n is handed over
    u32 first_system_register = 0; // where those numbers start: after the user-data registers
    u32 step_limit = 200000;
};

// Runs one thread of a compute program over `memory`: `group` is its group's number and `thread`
// its place in the group; `writer` names it in the overlay. A barrier, a texture instruction or
// an export is reported as not implemented: one thread run alone cannot do them right.
RunReport RunComputeThread(const ComputeRun& run, const u32 group[3], const u32 thread[3], u32 writer,
                           ComputeMemory& memory);

const char* StatusName(RunStatus status);

} // namespace Gcn
