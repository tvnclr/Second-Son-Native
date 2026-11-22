// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <vector>

#include "base/types.h"

// The lists of graphics pipelines made at the start (src/gpu/renderer.cpp, PrepareAtStart).
//
// A pipeline is known by a recipe: everything its two programs are translated from and the fixed
// state it is made with, with the programs' code named by a hash of its bytes, never by the
// translation. So a recipe stays good when the translator changes: the start translates the
// programs again (the code comes from the store of code kept by earlier runs, or from the game's
// shader packs) and makes the pipeline from the new translation.
//
// Two lists are read at the start: the one shipped with the port (assets\pipelines.bin, made from
// the project's test runs) and the player's own (<user_dir>\gpu\pipelines.bin), to which every
// recipe the renderer meets that neither list holds is added at once.
//
// A list file: "SSNP", the version (4 bytes), then records: 2 bytes of length and the recipe's
// bytes (Encode). A list of another version is not read (the recipes' fields changed meaning).
// A recipe is named by the hash of its bytes (Id). The renderer normalizes movable program
// addresses before writing new records and while preparing legacy lists.
namespace Gpu::PipelineList {

inline constexpr u32 kVersion = 1;

// The vertex program and what its translation depends on (renderer.cpp, VertexFor).
struct VertexPart {
    u64 address = 0;          // guest PC when used as data, otherwise the program's copy address
    u64 code = 0;             // CodeHash of its code with the description after it
    u32 bytes = 0;
    s32 call_register = -1;   // the user-data pair that holds its fetch routine's address; -1: none
    u64 routine_address = 0;  // guest PC or the fetch copy's address (0: none)
    u64 routine_code = 0;     // CodeHash of its words, up to and with the one that returns
    u32 routine_words = 0;
    bool formats_known = false;          // the strides and formats below are built in
    std::vector<u32> buffers;            // two words per buffer it reads through (Gcn::BufferWords)
    std::vector<u8> kinds;               // the kind of each texture it reads (empty: reads none)
};

// The pixel program and the GPU state its translation depends on (Gcn::PixelSetup, without the
// test fields: recipes are not kept for test translations).
struct PixelPart {
    u64 address = 0;
    u64 code = 0;
    u32 bytes = 0;
    u32 input_control[32] = {};
    u32 input_layout = 0, export_formats = 0, targets = 0, sampler_degamma = 0, early_tests = 0;
    u32 dual_source = 0, linear_attributes = 0, whole_attributes = 0;
    u8 texture_kind[32] = {};
};

struct Recipe {
    VertexPart vertex;
    bool has_pixel = false;
    PixelPart pixel;
    // The pipeline's fixed state (renderer.cpp, PipelineKey): 1 depth, 2 depth clamp, 4 the
    // stand-in pixel program, 8 clip space z from -w; the topology, the write mask, and per colour
    // target its format and blend register.
    u32 flags = 0, topology = 0, write_mask = 0;
    u32 formats[8] = {}, blend[8] = {};
};

// The player's folder for the renderer's own files (<user_dir>\gpu: this list, the code of the
// programs it names, the driver's pipeline cache), the player's list, and the shipped list
// (assets\pipelines.bin in the project folder, else next to the program; empty: none there).
std::wstring PlayerFolder();
std::wstring PlayerListPath();
std::wstring ShippedListPath();

// FNV-1a over bytes: the name of a program's code (and of a recipe, Id).
u64 CodeHash(const u8* bytes, size_t count);

std::vector<u8> Encode(const Recipe& recipe);
bool Decode(const u8* data, size_t bytes, Recipe* out);
inline u64 Id(const std::vector<u8>& encoded) { return CodeHash(encoded.data(), encoded.size()); }

// Every record of a list file, each once, in the file's order. False with a reason when the file
// is not there or is not a list of this version (a record cut short at the end is dropped).
bool Read(const std::wstring& path, std::vector<std::vector<u8>>* records, std::string* why);
// Adds records at the end of a list file, made with its header when it is not there.
bool Append(const std::wstring& path, const std::vector<std::vector<u8>>& records);
// --pipeline_list_out: the records of the player's list added to those of `to` (the list shipped
// in the repository), the whole written again in the order of their names, so that the file
// changes only where recipes were added. The process's exit code.
int Merge(const std::wstring& to);

} // namespace Gpu::PipelineList
