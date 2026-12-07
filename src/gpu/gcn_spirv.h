// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "base/types.h"

// Translates the game's shader programs (machine code of the PS4's GPU) into SPIR-V, the format
// Vulkan takes (src/gpu/gcn_spirv.cpp). The translation keeps the program's own view of the
// world: registers, and memory read through addresses the program computes itself. On the PS4
// the GPU reads the same memory as the CPU; here the graphics card is handed that memory as one
// array of 32-bit words, and a read at address A becomes element (A - base) / 4 of the array.
//
// Textures are the exception: the card cannot use them where they lie. A program names a texture
// by a descriptor it loads into registers; the translator works out where each descriptor comes
// from (ProgramResources), the renderer reads them before a draw, puts the textures on the card and
// tells the program, through ShaderConstants, in which slot of the texture array each one sits.
//
// The interpreter in gcn_interp.cpp runs vertex programs on the CPU and is the reference the
// translator is checked against.
namespace Gcn {

// Size of the texture array the programs index. The city uses more than 2048 textures within a
// few seconds (16/11 long runs); a slot number travels as 16 bits (ShaderConstants).
inline constexpr u32 kTextureSlots = 8192;
// Added to a slot number by the renderer when the card holds that texture at four times the size
// its descriptor gives (the button glyph atlas, gpu/textures.cpp). The programs index the arrays
// without it, and keep the game's sizes: a size asked for is divided by four, a pixel read by its
// whole-number place (image_load) and a pixel offset are taken in the game's pixels.
inline constexpr u32 kSlotFourTimes = 0x8000;
static_assert(kTextureSlots <= kSlotFourTimes);
inline constexpr u32 kSamplerSlots = 128;
inline constexpr u32 kIntegerTextureSlots = 32; // textures of whole numbers (stencil)
inline constexpr u32 kStorageSlots = 4;         // textures one program can write to
inline constexpr u32 kVolumeTextureSlots = 256; // three-dimensional textures (the game has dozens: colour tables)
inline constexpr u32 kMaxProgramTextures = 32;
inline constexpr u32 kMaxProgramSamplers = 16;
// A vertex program's textures and samplers beyond these read as zero (the game's read two
// textures through one sampler: the fog of glass, effects and particles).
inline constexpr u32 kMaxVertexTextures = 4;
inline constexpr u32 kMaxVertexSamplers = 8;
inline constexpr u32 kGlobalStoreWords = 16384; // the GPU's global store, in 32-bit words
inline constexpr u32 kWrittenPieceWords = 4096; // words of memory one "written" flag stands for (16 KiB)
inline constexpr u32 kWrittenLineWords = 16;    // words of memory one "written" byte stands for (64 bytes)

// What a translated program expects around it; the renderer provides it.
//   descriptor set 0, binding 0   the memory array (a storage buffer)
//   descriptor set 0, binding 1   the GPU's global store: uint words[kGlobalStoreWords]
//   descriptor set 0, binding 2   the memory array again, as the game's own pages (binding 0 may
//                                 be a copy inside the card): written by the programs whose
//                                 written buffers could not all be found from their code
//   descriptor set 0, binding 3   "written" flags, one word per kWrittenPieceWords words of the
//                                 memory: the other programs set them where they write, and the
//                                 renderer copies those pieces back to the game's pages
//   descriptor set 0, binding 4   "written" lines: one byte per kWrittenLineWords words, set with
//                                 the flag (SetLineFlags), so that only the lines a program wrote
//                                 are copied back
//   descriptor set 1, binding 0   texture2DArray textures[kTextureSlots]
//   descriptor set 1, binding 1   sampler samplers[kSamplerSlots]
//   descriptor set 1, binding 2   utexture2DArray integer_textures[kIntegerTextureSlots]
//   descriptor set 1, binding 3   texture3D volume_textures[kVolumeTextureSlots]
//   descriptor set 2, binding 0   writeonly image2DArray written[kStorageSlots]
// Every texture is a stack of layers on the card: a plain picture is a stack of one, a cube map
// a stack of its six faces (the programs work out the face and the place on it themselves).
//   push constants                ShaderConstants
struct ShaderConstants {
    u32 vertex_user_data[16]; // the vertex stage's user-data registers (s0..s15 at its start);
                              // a compute program's, when one runs
    u32 memory_base;          // low 32 bits of the address of the array's first word
    u32 memory_last_word;     // index of the array's last word; reads beyond it land on it
    u32 pixel_user_data[16];  // the pixel stage's user-data registers
    u16 texture_slot[kMaxProgramTextures]; // where the pixel program's n-th texture sits
    u8 sampler_slot[kMaxProgramSamplers];  // and its n-th sampler
    u16 vertex_texture_slot[kMaxVertexTextures]; // the same for the vertex program's textures
    u8 vertex_sampler_slot[kMaxVertexSamplers];  // and samplers
    // The draw's user clip plane 0 (PA_CL_UCP_0, enabled by PA_CL_CLIP_CNTL bit 0), as float bits:
    // every vertex program writes dot(plane, position) as clip distance 0, and the card drops what
    // is on the negative side (a water reflection drops what lies under the water). All zero when
    // the plane is off: nothing is dropped.
    u32 clip_plane[4];
};
// The translator's push-constant block has the same layout (its member offsets are written out in
// gcn_spirv.cpp). Cards may give no more than 256 bytes of push constants: 8 are left.
static_assert(sizeof(ShaderConstants) == 248);
static_assert(offsetof(ShaderConstants, clip_plane) == 232);

struct Translation {
    bool ok = false;
    std::string error;      // why not, when ok is false
    std::vector<u32> spirv;
    // Vertex programs: the program calls a subroutine whose address it takes from this user-data
    // register pair (the vertex-fetch routine); -1 when it calls none. The translation contains
    // that subroutine: it is only valid while the pair holds `call_target`.
    s32 call_register = -1;
    u64 call_target = 0;
    u32 parameters = 0;     // vertex: bit n = writes parameter n (output location n)
    u32 targets = 0;        // pixel: bit n = writes colour target n (output location n)
    u32 instructions = 0;
    u32 blocks = 0;         // 1 = straight-line code
    bool reads_textures = false; // a texture read that is not translated yet: it gives zero
    // Compute: a buffer write through the buffer's format (BUFFER_STORE_FORMAT_*). The packed
    // formats (10-11-11 and the like) are not converted; the caller checks the buffers it hands over.
    bool stores_formatted = false;
    // The textures the program writes (indices into ProgramResources::textures); the
    // n-th one is written through element n of the `written` array.
    std::vector<u8> stored;
    // How the program's flow was laid out when it has more than one block: empty for structured
    // (or guarded) code, else why it fell back to one switch in a loop (SetStructuredFlow).
    std::string flow_fallback;
    // The emitted module contains a PC literal from s_getpc or s_swappc. For graphics the
    // separate InspectGraphicsCode check also accounts for dead link values and bounded flow.
    bool uses_address = false;
};

// Programs with loops: structured SPIR-V loops (true, the default) or one switch in a loop that
// picks the next block (false: the older form, kept to compare against). For all later translations.
void SetStructuredFlow(bool structured);
// Test only (gpu_test_no_exec_select): a vector register write keeps no old value for lanes that
// are off, which is WRONG where lanes diverge; for the most a smarter translation could gain.
void SetNoExecSelect(bool on);
// Programs that write memory also mark the 64-byte lines they write (binding 4, one byte each:
// needs 8-bit integers in storage buffers). For all later translations.
void SetLineFlags(bool on);
// Vertex programs give the card their distance to the user clip plane (ShaderConstants::clip_plane:
// needs the card's shaderClipDistance; true until told otherwise). For all later translations.
void SetClipDistance(bool on);
bool ClipDistance();
// Vertex programs may write memory through buffer descriptors (whole words; needs the card's
// vertexPipelineStoresAndAtomics; true until told otherwise): the game's 63DC0A0C does. Without
// it such a program is not translated. For all later translations.
void SetVertexStores(bool on);
bool VertexStores();
// Test runs: a number that changes nothing but the SPIR-V's bytes (an unused constant), so that
// the driver has to make every pipeline as if it had never seen it, as after a change of the
// translator. 0: none. For all later translations.
void SetSalt(u32 salt);

// A vertex program. Outputs: the position (built-in) and one vec4 per parameter written.
// `capture_position` also marks the position for capture into buffer 0 (16 bytes a vertex),
// which is how the result is compared with the interpreter's.

// Where a program's texture and sampler descriptors come from. A descriptor is a run of words
// (8 for a texture, 4 for a sampler) either in the user-data registers or in memory the program
// loads through a pointer; such a load can itself start from a loaded pointer.
struct ProgramResources {
    struct Load {
        s16 parent;      // -1: the address is in user-data registers `word` and `word + 1`;
        u16 word;        //     otherwise in words `word`, `word + 1` of loads[parent]
        u32 offset;      // bytes added to the address
        u32 words;
    };
    struct Ref {
        s16 load;        // -1: user-data registers from `word` on; else words of loads[load]
        u16 word;
        u8 compare = 0;  // samplers: 1 when the program uses it for reads that compare (shadows)
    };
    std::vector<Load> loads;
    std::vector<Ref> textures;
    std::vector<Ref> samplers;
    // The buffer descriptors (4 words each) the program writes the game's memory through, and
    // whether it also writes through one whose place could not be followed.
    std::vector<Ref> written_buffers;
    bool written_unknown = false;
    // The buffer descriptors the program reads through whose place could be followed. Their
    // stride and format rarely change for a program: a translation can have them built in.
    std::vector<Ref> read_buffers;
    // The buffer descriptors of its scalar buffer loads (s_buffer_load: constants).
    std::vector<Ref> scalar_buffers;
    // It also reads memory whose place could not be followed: a scalar load from a pointer that was
    // computed or with an offset in a register, a buffer read or write through a descriptor that
    // was computed. Then `loads` and the lists above do not hold all it can read (ReadPlaces).
    bool read_unknown = false;
};
// The words of a buffer descriptor a translation can have built in: word 1 with only the stride
// (bits 16..29), and word 3 (what each component receives, number format, data format).
using BufferWords = std::array<u32, 2>;

// A vertex program (see above). `known_buffers`, when given, has one entry per
// ProgramResources::read_buffers of the program (VertexLayout): the translation then holds
// those strides and formats as constants, which makes the fetch of a vertex's attributes short,
// and is only valid for draws whose descriptors have the same words.
// `texture_kinds`, when given, has kMaxProgramTextures entries, one per ProgramResources::textures
// of the program (kTexture...; only the first kMaxVertexTextures may be other than kTextureNone):
// the program's texture reads then read those textures; without it they give zero.
Translation TranslateVertexProgram(u64 program, const u32 user_data[16], bool capture_position,
                                   const std::vector<BufferWords>* known_buffers = nullptr,
                                   const u8* texture_kinds = nullptr);

// What the renderer needs to know about a vertex program before it asks for a translation: the
// subroutine it calls (as in Translation) and the buffers it reads through.
struct VertexLayout {
    bool ok = false;
    s32 call_register = -1;
    u64 call_target = 0;
    ProgramResources resources; // loads, read_buffers, and the textures and samplers it reads
};
struct CodeSnapshot;
VertexLayout AnalyzeVertexProgram(u64 program, const u32 user_data[16], CodeSnapshot* code = nullptr);

// What a program does with one of its textures (bits of ImageUse::how).
inline constexpr u8 kUseSample = 1;   // filtered read
inline constexpr u8 kUseCompare = 2;  // filtered read compared with a reference (shadow maps)
inline constexpr u8 kUseLoad = 4;     // read of one pixel by its number
inline constexpr u8 kUseGather = 8;   // read of the four pixels around a place
inline constexpr u8 kUseStore = 16;   // write
inline constexpr u8 kUseOther = 32;   // size queries, atomic operations

struct ImageUse {
    s16 texture; // index into ProgramResources::textures, -1 when the source was not found
    u8 how;
};

struct ProgramInfo {
    bool ok = false;
    std::string error;
    ProgramResources resources;
    std::vector<ImageUse> uses; // one entry per texture
    u32 attributes = 0; // pixel programs, bit n: the program reads interpolated attribute n
    u32 instructions = 0;
    bool writes_memory = false; // stores through buffer descriptors
    bool uses_global_store = false; // GDS instructions (ds_append, ds_consume): the GPU's global store
    // The program's name in the game's shader files: the first hash of its description (the
    // 28 bytes starting "OrbShdr" after its code), as other ports name programs. 0: none found.
    u32 hash = 0;
};
// What can be known about a pixel or compute program from its code alone.
ProgramInfo AnalyzeProgram(u64 program, CodeSnapshot* code = nullptr);

struct TextureWords {
    u32 w[8];
};
struct SamplerWords {
    u32 w[4];
};
// The descriptors a program would load right now, in the order of `resources`. False when a
// pointer leads outside mapped memory.
// `written`, when given, receives the buffer descriptors of ProgramResources::written_buffers.
bool ReadResources(const ProgramResources& resources, const u32 user_data[16],
                        std::vector<TextureWords>* textures, std::vector<SamplerWords>* samplers,
                        std::vector<std::array<u32, 4>>* written = nullptr,
                        std::vector<u64>* texture_addresses = nullptr);
// The places in memory the program can read right now, as {address, bytes}: the words of every
// load, and every buffer it reads or writes through (scalar loads, buffer loads, buffer writes: a
// write of a part of a line needs the rest of the line current). Textures are not included.
// False when the program also reads places that cannot be followed (read_unknown): the caller
// then has to guess from the user data. A pointer that leads nowhere reads as zero (no place).
bool ReadPlaces(const ProgramResources& resources, const u32 user_data[16],
                std::vector<std::pair<u64, u64>>* places);

// The GPU state a pixel program's translation depends on.
// What feeds one attribute of a pixel program, from its register (SPI_PS_INPUT_CNTL_n): bits 0..4
// the vertex parameter, bit 5 a constant instead (bits 8..9 say which), bit 10 flat (the value the
// first vertex gave, not interpolated). Bit 5 counts only without bit 10: a flat attribute reads
// its parameter all the same. The game's particle programs hand each particle's record number and
// its figure in the atlas to the pixel program that way (0x427: parameter 7, flat); read as a
// constant (until 19/11/2026) every particle used record 0 and figure 0: rain drops were white
// discs and smoke came in wide bright bands. `flat_reads_parameter` false: as before (a test).
inline constexpr u32 PixelInputControl(u32 reg, bool flat_reads_parameter = true) {
    const u32 control = reg & 0x73F;
    return flat_reads_parameter && (control & 0x420) == 0x420 ? control & ~0x20u : control;
}
static_assert(PixelInputControl(0x427) == 0x407);        // flat with bit 5: parameter 7 is read
static_assert(PixelInputControl(0x020) == 0x020);        // not flat: the constant
static_assert(PixelInputControl(0x407) == 0x407);        // flat without bit 5: as it is
static_assert(PixelInputControl(0x427, false) == 0x427); // the test option: as before

struct PixelSetup {
    u32 input_control[32]; // per attribute: what feeds it (PixelInputControl); bit 5: a constant
    u32 input_layout;      // which registers hold what at the start (SPI_PS_INPUT_ADDR)
    u32 export_formats;    // how packed colours are encoded, 4 bits a target (SPI_SHADER_COL_FORMAT)
    u32 targets;           // bit n: colour target n exists; colours for the others are dropped
    u32 sampler_degamma;   // bit n: the program's n-th sampler asks the GPU to turn what it reads
                           // from sRGB into linear light (the colours, not the fourth component)
    u32 early_tests;       // 1: the game says this draw's program neither kills pixels nor changes
                           // depth, stencil or coverage (DB_SHADER_CONTROL): depth and stencil are
                           // tested and written before the program runs, hidden pixels cost nothing
    u32 dual_source;       // 1: the draw blends target 0 with two colours of the program: its
                           // export to target 1 is that second colour, not a picture's
    u32 linear_attributes; // 1: attributes the program interpolates with the screen-space weights
                           // are interpolated that way (0: the usual way, as before 18/11/2026)
    u32 whole_attributes;  // 1: an interpolated attribute turned into an integer is first made the
                           // whole number it is next to (the PS4 interpolates a value that is the
                           // same at the three corners exactly; the card may not)
    u32 debug_attribute;   // test runs (gpu_debug_ps): 1 + the attribute whose first three values the
                           // program writes to target 0 instead of its colours, each as log2(1 + |x|)
                           // with the sign of x, so that any size can be read back, and 4096 as the
                           // fourth, to tell its pixels from the others (0: its own colours)
    u32 debug_register;    // the same for three registers from this one + 1 on, as they are when the
                           // program ends (0: none)
    u32 debug_at;          // with debug_register: 1 + the byte offset of an instruction; the registers are
                           // the ones it left (zero where it did not run) instead (0: at the end)
    u32 debug_end_register; // with debug_at: the third value is this register + 1 as the program ends
                            // instead (0: the third caught one), to tell pixels apart by a final value
    u8 texture_kind[kMaxProgramTextures]; // per texture: one of the kinds below
    bool pixel_stores = false; // enable fragment GDS append, buffer stores and storage image writes
};
inline constexpr u8 kTextureNone = 0;  // reads of it give zero
inline constexpr u8 kTexture2D = 1;    // a two-dimensional texture with float results
inline constexpr u8 kTexture1D = 2;    // a one-dimensional one: the program gives one coordinate
inline constexpr u8 kTextureArray = 3; // layers: the program gives the layer as a third coordinate
inline constexpr u8 kTextureCube = 4;  // six faces: the program gives the place on a face (each
                                       // coordinate plus one) and the face's number
// A program counts eight layers for each cube of an array of cubes (the third coordinate is
// 8 * cube + face); the picture has six.
inline constexpr u32 CubeArrayLayer(u32 given) { return given - 2 * (given / 8); }
static_assert(CubeArrayLayer(5) == 5);   // a single cube: unchanged
static_assert(CubeArrayLayer(8) == 6);   // the second cube's first face
static_assert(CubeArrayLayer(21) == 17); // the third cube's last face
inline constexpr u8 kTextureUint = 5;  // two-dimensional, whole numbers: lives in the integer array
inline constexpr u8 kTexture3D = 6;    // a volume: lives in the volume array
inline constexpr u8 kTexture1DArray = 7; // layers of one-dimensional ones: the program gives one
                                         // coordinate and then the layer

// A pixel program. Inputs: one vec4 per vertex parameter it reads; outputs: one vec4 per colour
// target it writes.
Translation TranslatePixelProgram(u64 program, const PixelSetup& setup);

// The GPU state a compute program's translation depends on.
struct ComputeSetup {
    u32 threads[3];            // threads in a group along x, y, z
    u32 group_number_axes;     // bit n: the group's number along axis n is handed to the program
    u32 first_system_register; // where those numbers start: after the user-data registers
    u32 shared_words;          // size of the memory the threads of a group share
    u8 texture_kind[kMaxProgramTextures];
    // Branches on exec and vcc, and "some lane" tests, are decided by the threads of the card's
    // subgroup together (a vote), as the GPU decides them for its whole wave; off: every thread
    // decides alone. Threads that decide alone drift apart in loops whose body some skip.
    bool wave_votes = true;
    // The group is one PS4 wave (64 threads) whose threads read what the others stored, counting
    // on the wave running them in lockstep: a barrier follows every buffer store, and every
    // branch is decided by the whole group (GroupAny), as the wave decides it, so that all threads
    // reach those barriers together. The card's subgroups are only 32 threads on NVIDIA.
    bool lockstep = false;
    // Test runs (gpu_debug_cs): 1 + the byte offset of an instruction in the program, and 1 + the
    // first of three registers caught right after it; the program's texture writes then store
    // them (log2(1 + |x|) with x's sign, and 4096 fourth) instead of its colours. 0: off.
    u32 debug_at = 0;
    u32 debug_register = 0;
};
// A compute program: it reads and writes the game's memory and textures. One invocation is one
// thread of a group; its memory writes are word-sized and aligned.
Translation TranslateComputeProgram(u64 program, const ComputeSetup& setup);

// A copy of a program's code (with the description after it), taken from the game's memory in
// an earlier run, to translate the program again before the game has loaded it (the renderer's
// cache of compute programs). While one is set on a thread, the translations on that thread
// read the code from `bytes` as if it lay at `address`, and no other memory.
struct CodeImage {
    u64 address = 0;
    const u8* bytes = nullptr;
    u64 size = 0;
    const CodeImage* next = nullptr; // a separately mapped fetch routine, if any
};
void SetCodeImage(const CodeImage* image); // null: the game's memory again

// The bytes analysis read, including the vertex fetch routine and the shader description.
// An unreadable range also belongs to the result: it can become readable when a pack is loaded.
// A new frame: every snapshot compares its bytes with the game's memory again at its next
// MatchesGuest, and then once more only in the following frame (the compare of every program at
// every draw cost the walker 0.4 ms a frame: replays, 03/12/2026).
void NextCodeEpoch();

struct CodeSnapshot {
    void Remember(u64 address, const void* bytes, size_t size);
    void Finish();
    bool MatchesGuest() const;
    // These views borrow the snapshot's bytes. The last image links to the preceding ones.
    std::vector<CodeImage> Images() const;

private:
    struct Range {
        u64 address = 0;
        std::vector<u8> bytes;
    };
    std::vector<Range> ranges_;
    mutable u64 matched_epoch_ = 0; // MatchesGuest: the epoch (NextCodeEpoch) in which the bytes last compared equal
    std::vector<std::pair<u64, size_t>> unreadable_;
};

// Checks that all reachable graphics instructions come from these spans and reports the
// spans whose PC is used as data. The known fetch call and its return are control flow.
struct GraphicsCodeUse {
    bool bounded = false;
    bool program_address = true;
    bool routine_address = true;
};
GraphicsCodeUse InspectGraphicsCode(const CodeImage& image, s32 call_register);

} // namespace Gcn
