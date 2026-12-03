// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <map>
#include <memory>
#include <set>
#include <span>
#include <vector>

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
    TooLarge,           // a shader run read more of the game's memory than its check holds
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
// `parameter_mask` which of them it exported. With `memory`, capture the reads for the vertex check.
struct ComputeMemory;
RunReport RunVertexProgram(u64 program, const u32 user_data[16], u32 vertex_id, u32 instance_id,
                           float position[4], float (*parameters)[4] = nullptr, u32* parameter_mask = nullptr,
                           ComputeMemory* memory = nullptr);

// How a value depends on float rounding, which the card and the CPU need not do alike: the
// compute check compares such words more loosely (docs/compute-check.md, section 8).
// Ordered is the strongest: a value that depends on the order the card's threads ran in (the old
// value an atomic hands back) cannot be compared word for word at all.
enum class Rounding : u8 {
    Exact,   // raw data, or exact integer math on it: the card must give the same bits
    Rounded, // integer math on rounded values, or written under a condition that depends on them:
             // a difference is still reported, as one that may come from rounding
    Float,   // a float result: it may differ in its last bits (compared with a tolerance)
    Ordered, // depends on the threads' order: compared as a set (the same values, in any order)
};

// The interpreter checks' private copy of the game's memory, made one 4 KiB page at a time on
// first read. Compute writes go to an overlay. Nothing it does reaches the game.
struct ComputeMemory {
    u64 low = 0, high = 0;           // the range the card sees; reads and writes outside it fail
    size_t most_pages = 4096;        // 16 MiB of inputs at most (TooLarge)
    size_t most_written = 1u << 20;  // words written at most (TooLarge)
    static constexpr u32 kManyReaders = 0xFFFFFFFF;
    static constexpr u32 kManyWriters = 0xFFFFFFFF; // Word::writer of a word several threads' atomics changed
    struct Page {
        u32 words[1024];
        u64 read[16];      // a bit per word: the run read it
        u32 reader[1024];  // the writer number + 1 of the thread that read it, kManyReaders when
                           // more than one did; 0: none

        // Index in `card` of the first differing word the interpreter read, or card.size().
        size_t FirstDifferentWord(std::span<const u32> card, u32 first) const;
    };
    std::map<u64, std::unique_ptr<Page>> pages; // by page address
    struct Word {
        u32 value;
        u32 writer;        // the thread that wrote it (kManyWriters: atomics of several threads)
        u32 offset;        // the store's distance from the program's start, in bytes
        Rounding rounding; // of the value, of its address, and of the lane being on
        u8 atomic = 0;     // the atomic instruction that changed it last (MUBUF numbering); 0: a store
        u8 part = 0;       // which word of its store it is (0..3)
        u32 parts = 0xFFFFFFFFu; // the bits stores wrote (8- and 16-bit parts merged into the word)
        Rounding value_rounding = Rounding::Exact; // of the value alone, for Ordered words compared as sets
        bool decided_by_order = false; // written under a lane mask that depends on the threads' order:
                                       // which threads write at all is the order's choice
        bool decided_by_rounding = false; // written under a lane mask or after a branch that depends
                                          // on rounding: which threads write may differ on the card
    };
    std::map<u64, Word> written; // the run's writes, by word address
    // Threads that talked to each other through memory: on the card they run side by side, here
    // one after another, so the order is not the card's and the run proves nothing. Counted when
    // a thread reads what another wrote, writes what another read, or writes another value over
    // another thread's; atomics of several threads on one word are not (that is what they are for),
    // but a plain read or write of a word another thread's atomic changed is.
    u32 cross_thread = 0;
    u64 cross_address = 0; // the last such word
    // Stores (by their place in the program) of which a thread's, placed by the threads' order,
    // fell outside its buffer: the buffer is full, and which threads' stores land in it is then
    // the order's choice (a limited number of places handed out by an atomic counter).
    std::set<u32> cut_by_order;
    // The run's own copy of the GPU's global store (the counters of ds_append and ds_consume),
    // empty when the caller gives none; and the words the run counted in or out.
    std::vector<u32> global_store;
    std::set<u32> global_used;
    std::set<u32> global_by_rounding; // counted under a lane mask or branch that is not exact
    // The group's shared memory (LDS), for the threads of one group, run one after another; set
    // anew (zeros) when a thread of another group starts. Per word: its rounding, and the thread
    // that last wrote it and that read it (writer number + 1; kManyReaders), to see threads that
    // talk through it (barriers are not followed yet).
    std::vector<u32> lds, lds_writer, lds_reader;
    std::vector<Rounding> lds_rounding;
    u32 lds_group[3] = {};
    bool lds_set = false;
};

// One compute program and the registers its threads start from.
struct ComputeRun {
    u64 program = 0;
    u32 user_data[16] = {};
    u32 threads[3] = {1, 1, 1};
    u32 group_number_axes = 0;     // bit n: the group's number along axis n is handed over
    u32 first_system_register = 0; // where those numbers start: after the user-data registers
    u32 step_limit = 200000;
    u32 shared_words = 0;          // the group's shared memory, in words (0: 8192, as the translator)
};

// Runs one thread of a compute program over `memory`: `group` is its group's number and `thread`
// its place in the group; `writer` names it in the overlay. Whole-word buffer stores (dword to
// dwordx4) and buffer atomics go to the overlay, with their rounding. A barrier, a texture
// instruction or an export is reported as not implemented: one thread run alone cannot do them
// right.
RunReport RunComputeThread(const ComputeRun& run, const u32 group[3], const u32 thread[3], u32 writer,
                           ComputeMemory& memory);

enum class PixelImageOp : u8 { Load, LoadMip, GatherLz, Store };

struct PixelImageAccess {
    PixelImageOp op;
    const u32* image;   // eight GCN descriptor words
    const u32* sampler; // four GCN descriptor words for gathers, null otherwise
    u32 coordinates[3]; // x, y, and mip for loads and stores, float UV bits for gathers
    u32 mask;
};

// A single covered fragment. The caller supplies rasterized attributes and the bound image
// operations from its fixture or capture. Image loads use RGBA order, gathers use the four
// hardware gather positions, and image stores receive four RGBA words. Return false for a missing
// image access. The buffer records and GDS counters use the compute check's memory overlay.
struct PixelRun {
    u64 program = 0;
    u32 user_data[16] = {};
    u32 initial_vgprs[16] = {};
    float attributes[32][4] = {};
    bool (*image_access)(void* context, const PixelImageAccess& access, u32 (&rgba)[4]) = nullptr;
    void* image_context = nullptr;
    u32 step_limit = 200000;
};

RunReport RunPixelFragment(const PixelRun& run, u32 writer, ComputeMemory& memory);

// A read of fixed-function inputs (indirect dispatch counts or vertex indices) through `memory`.
// The words count as read, like any input, but by no shader thread.
RunStatus ReadComputeMemory(ComputeMemory& memory, u64 address, void* out, u32 bytes);

const char* StatusName(RunStatus status);

// The format and opcode of an instruction word as one number (format << 16 | opcode), for counting
// what the interpreter lacks; InstructionClassName writes it as "MUBUF 50".
u32 InstructionClass(u32 word);
void InstructionClassName(u32 instruction_class, char* out, size_t size);

} // namespace Gcn
