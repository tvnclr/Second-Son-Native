// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "base/types.h"

// The compute programs of the game, read from its own files before it loads any of them.
//
// The game keeps its shaders in packs (the *.xpps files). A pack holds each program's machine code,
// which ends with a 28-byte description that starts "OrbShdr", and, in a table of its own, one
// header per compute program with the registers a dispatch of it sets:
//
//   word 0  bits 0..22 the size of the code with its description, bit 23 a flag, bits 24..31 how
//           many usage slots follow the header
//   word 1  sizes of data the program brings along
//   word 2  COMPUTE_PGM_LO as it was when the pack was made (a stale address / 256, or a small
//           number in the packs made first): of no use as an address, but it gives the headers'
//           order
//   word 3  COMPUTE_PGM_HI: 0
//   word 4  COMPUTE_PGM_RSRC1      word 5  COMPUTE_PGM_RSRC2
//   word 6, 7, 8  threads in a group along x, y, z
//
// Nothing in a header says where its code is in the file, but the packs keep both in the same
// order: the headers sorted by word 2 and the code blocks sorted by their place in the file pair
// up one to one, and the two sizes of every pair are equal (checked for every pair, and a pack
// where that fails is left alone). Found on 18/11/2026 in the 4652 compute programs of the game's
// main pack; it holds for all 326 packs of version 1.07 that have compute programs (37069
// programs, 8049 different ones; the 1621 packs, 21.7 GB, are read in about 20 s).
namespace Gpu::ShaderPacks {

struct ComputeProgram {
    const u8* code = nullptr; // the code and, after it, its description; valid during the call only
    u32 bytes = 0;
    u32 resources1 = 0, resources2 = 0; // COMPUTE_PGM_RSRC1, COMPUTE_PGM_RSRC2
    u32 threads[3] = {};
    u32 hash = 0; // the first hash of the description: the program's name in other ports
};

struct Totals {
    u32 files = 0;         // packs read
    u32 with_programs = 0; // of them, with compute programs
    u32 refused = 0;       // of those, left alone: headers and code did not pair up
    u64 bytes = 0;         // read
    u64 programs = 0;      // handed over (the same program comes in many packs)
    double milliseconds = 0;
    std::vector<std::wstring> refused_names; // the first few
};

// A program of another stage: its code with the description after it, and the stage as the
// description names it (0 pixel, 1 vertex; the rest are the geometry and tessellation stages).
struct OtherProgram {
    const u8* code = nullptr; // valid during the call only
    u32 bytes = 0;
    u32 kind = 0;
    u32 hash = 0;
};

struct FetchRoutine {
    const u8* code = nullptr; // valid during the call only
    u32 words = 0;            // includes the s_setpc_b64 return
};

// Optional provenance and draw inputs for offline analysis. Pointers borrow the mapped pack.
struct PackAudit {
    std::function<void(const std::wstring&, u64, const OtherProgram&)> block;
    std::function<void(const std::wstring&, u64, const ComputeProgram&)> compute;
    std::function<void(const std::wstring&, u64, const FetchRoutine&)> vertex_binding;
    std::function<void(const std::wstring&, u64, u32, u32, u32)> pixel_binding;
    std::function<void(const std::wstring&)> unreadable;
    std::function<void(const std::wstring&, u64, u32)> unresolved_description;
};

// Reads every pack under `game_folder`, with the files of `update_folder` (may be empty) in the
// place of the game's own of the same path, as the game sees them, on a few threads. `found` is
// called for every compute program, one call at a time (not on the caller's thread). `progress`,
// when given, is called now and then with the packs done and their number. `other`, when given,
// is called the same way for the programs of the other stages (of every pack, also those with no
// compute program). `fetch`, when given, also visits the fetch routines referenced by KCAP
// material passes.
Totals Scan(const std::wstring& game_folder, const std::wstring& update_folder,
            const std::function<void(const ComputeProgram&)>& found,
            const std::function<void(u32, u32)>& progress = {},
            const std::function<void(const OtherProgram&)>& other = {},
            const std::function<void(const FetchRoutine&)>& fetch = {}, const PackAudit* audit = nullptr);

} // namespace Gpu::ShaderPacks
