// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/runtime.h"
#include "host/upscaler.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <windows.h>

#include <atomic>

#include "base/log.h"
#include "base/utf8.h"
#include "core/addrspace.h"
#include "core/camera_timing.h"
#include "core/debug_moment.h"
#include "core/modules.h"
#include "core/tls.h"
#include "hle/hle.h"
#include "libs/gnm_gpu.h"
#include "libs/videoout.h"
#include "loader/module_image.h"

// Puts the game's program files into memory and connects them to each other and to this program.
//
// Facts this file rests on (from the census of the game's own files, local\analysis\census.md):
//
// * The executable is position independent; it is mapped at AddrSpace::kImageBase so addresses
//   found in analyses of the game are valid in a running process. Each further module goes to the
//   next 16 MiB boundary.
// * The linking tables are never mapped on the PS4 either: they are read from the file. Only
//   PT_LOAD and SCE_RELRO occupy memory.
// * A symbol is identified by its NID plus the library it belongs to. The game's own libc.prx
//   exports library "libc"; libSceFios2.prx imports the C functions it needs from the system's
//   "libSceLibcInternal", which is a different library with the same NIDs. Binding therefore
//   compares the library name too, so that Fios2 gets our implementation and not the game's libc.
// * The executable's entry point calls the executable's own DT_INIT. Only libraries have their
//   start routine called from here.
// * A library's start routine (DT_INIT) receives (argument size, argument pointer, a third
//   pointer that is null when the system starts the library). The executable's entry point
//   receives rdi = pointer to {int argc; pad; char* argv[]...} and rsi = a function to register
//   with atexit; it is an ordinary function entered with a call (its first instruction is
//   "push rbp").
namespace Linker {
namespace {

constexpr u64 kModuleSpacing = 16_MB;

struct Counters {
    u32 relative = 0, abs64 = 0, glob_dat = 0, jump_slot = 0, tls = 0, unknown = 0;
    u32 from_game = 0, from_hle = 0, stubs = 0;
    u32 tp_loads = 0;
};

// Where a symbol ended up. For thread-local symbols `value` is the offset inside the block of
// the module with TLS index `tls_index`; for everything else it is an address.
struct Target {
    u64 value = 0;
    u32 tls_index = 0;
    bool resolved = false;
};

struct Provider {
    Modules::Module* module = nullptr;
    u32 symbol = 0;
};

struct State {
    std::recursive_mutex lock;
    u64 next_base = AddrSpace::kImageBase;
    std::unordered_map<std::string, Provider> by_nid_and_library; // "NID#library"
    std::unordered_map<std::string, Provider> by_nid;             // first module that exports it
    std::vector<std::string> stubbed;                             // imports nothing provides
};

State& GetState() {
    static State* state = new State;
    return *state;
}

bool FileExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring Widen(std::string_view text) {
    return std::wstring(text.begin(), text.end()); // file names inside PS4 files are ASCII
}

// A file of the game: the update's copy wins over the base game's. Empty when neither has it.
std::wstring FindGameFile(const std::wstring& relative) {
    const Config::Settings& config = Config::Get();
    for (const std::wstring* folder : {&config.game_patch_dir, &config.game_base_dir}) {
        if (folder->empty()) {
            continue;
        }
        std::wstring path = *folder + L"\\" + relative;
        if (FileExists(path)) {
            return path;
        }
    }
    return {};
}

std::string NameForLog(const Loader::Symbol& symbol) {
    const std::string_view name = Hle::NameOf(symbol.nid);
    std::string text = symbol.library.empty() ? "?" : symbol.library;
    text += ':';
    text += name.empty() ? std::string_view(symbol.nid) : name;
    return text;
}

u32 ProtectionOf(const Loader::Segment& segment) {
    if (segment.type == Loader::kPtSceRelro) {
        return AddrSpace::kRead; // written by the relocations, read-only for the game
    }
    u32 prot = AddrSpace::kNone;
    if (segment.flags & Loader::kPfRead) {
        prot |= AddrSpace::kRead;
    }
    if (segment.flags & Loader::kPfWrite) {
        prot |= AddrSpace::kRead | AddrSpace::kWrite;
    }
    if (segment.flags & Loader::kPfExec) {
        prot |= AddrSpace::kRead | AddrSpace::kExec;
    }
    return prot;
}

// Reserves and fills the memory of one module and records it. Relocations come later, when the
// exports of every module are known.
Modules::Module* MapModule(Loader::ModuleImage&& image, std::string* error) {
    State& state = GetState();
    const u64 base = state.next_base;
    const u64 size = image.image_size;
    if (size == 0 || base + size > AddrSpace::kImageBase + AddrSpace::kImageSize) {
        *error = image.file_name + ": image of 0x" + std::to_string(size) +
                 " bytes does not fit the image area";
        return nullptr;
    }
    if (AddrSpace::Reserve(base, size, AddrSpace::kPageSize, true) != base) {
        *error = image.file_name + ": cannot reserve its address range";
        return nullptr;
    }
    if (!AddrSpace::Commit(base, size, AddrSpace::kRead | AddrSpace::kWrite)) {
        *error = image.file_name + ": cannot commit memory for its image";
        return nullptr;
    }
    for (const Loader::Segment& segment : image.segments) {
        if (segment.filesz != 0) {
            std::memcpy(reinterpret_cast<void*>(base + segment.vaddr),
                        image.file.data() + segment.data_offset, segment.filesz);
        }
    }
    state.next_base = AlignUp(base + size, kModuleSpacing);

    Modules::Module record;
    record.name = image.file_name;
    record.handle = static_cast<s32>(Modules::All().size());
    record.base = base;
    record.size = size;
    record.entry = image.entry != 0 ? base + image.entry : 0;
    record.init = image.has_init ? base + image.init : 0; // DT_INIT = 0 is a real address
    record.fini = image.has_fini ? base + image.fini : 0;
    if (image.proc_param_size != 0) {
        record.proc_param = base + image.proc_param;
        record.proc_param_size = image.proc_param_size;
    }
    if (image.eh_frame_hdr_size != 0) {
        record.eh_frame_hdr = base + image.eh_frame_hdr;
        record.eh_frame_hdr_size = image.eh_frame_hdr_size;
    }
    if (image.tls.present && image.tls.memsz != 0) {
        Tls::ModuleTls tls;
        tls.image_addr = base + image.tls.vaddr;
        tls.init_size = image.tls.filesz;
        tls.total_size = image.tls.memsz;
        tls.align = image.tls.align != 0 ? image.tls.align : 1;
        record.tls_index = Tls::RegisterModule(tls);
        if (record.tls_index == 0) {
            *error = image.file_name + ": its thread-local block could not be registered";
            return nullptr;
        }
    }
    // The file's bytes are in memory now; the tables stay.
    image.file.clear();
    image.file.shrink_to_fit();
    record.image = std::move(image);

    Modules::Module* module = Modules::Add(std::move(record));
    for (u32 i = 0; i < module->image.symbols.size(); ++i) {
        const Loader::Symbol& symbol = module->image.symbols[i];
        const bool exported = symbol.defined && !symbol.nid.empty() &&
                              (symbol.bind == Loader::SymbolBind::Global ||
                               symbol.bind == Loader::SymbolBind::Weak);
        if (!exported) {
            continue;
        }
        state.by_nid_and_library.emplace(symbol.nid + "#" + symbol.library, Provider{module, i});
        state.by_nid.emplace(symbol.nid, Provider{module, i});
    }
    LOG_INFO("linker", "%s mapped at 0x%llx..0x%llx (%zu segments, %zu symbols, TLS index %u)",
             module->name.c_str(), base, base + size, module->image.segments.size(),
             module->image.symbols.size(), module->tls_index);
    return module;
}

Target FromProvider(const Provider& provider) {
    const Loader::Symbol& symbol = provider.module->image.symbols[provider.symbol];
    Target target;
    target.resolved = true;
    target.tls_index = provider.module->tls_index;
    target.value = symbol.type == Loader::SymbolType::Tls ? symbol.value
                                                          : provider.module->base + symbol.value;
    return target;
}

// Finds what symbol `index` of `module` refers to. Binding order for an import:
//   1. an export with the same NID and library name in another game module;
//   2. a function or object of ours registered with Hle;
//   3. any game module that exports the NID under another library name (better than nothing:
//      the same NID is the same function name);
//   4. a stub that reports the call and returns 0, or zero-filled memory for an object.
Target Resolve(Modules::Module* module, u32 index, Counters& counters) {
    State& state = GetState();
    const Loader::Symbol& symbol = module->image.symbols[index];
    Target target;
    if (symbol.defined) {
        target.resolved = true;
        target.tls_index = module->tls_index;
        target.value =
            symbol.type == Loader::SymbolType::Tls ? symbol.value : module->base + symbol.value;
        return target;
    }
    if (symbol.nid.empty()) {
        // The unnamed local section symbol: thread-local relocations use it to say "this
        // module". The callers treat an unresolved target that way.
        if (symbol.bind != Loader::SymbolBind::Local) {
            LOG_WARN("linker", "%s: symbol %u is undefined and has no NID", module->name.c_str(),
                     index);
        }
        return target;
    }
    if (auto it = state.by_nid_and_library.find(symbol.nid + "#" + symbol.library);
        it != state.by_nid_and_library.end() && it->second.module != module) {
        ++counters.from_game;
        return FromProvider(it->second);
    }
    if (symbol.type == Loader::SymbolType::Tls) {
        LOG_ERROR("linker", "%s: thread-local import %s has no provider", module->name.c_str(),
                  NameForLog(symbol).c_str());
        return target;
    }
    if (void* ours = Hle::Find(symbol.library, symbol.nid)) {
        ++counters.from_hle;
        target.resolved = true;
        target.value = reinterpret_cast<u64>(ours);
        return target;
    }
    if (auto it = state.by_nid.find(symbol.nid);
        it != state.by_nid.end() && it->second.module != module) {
        LOG_INFO("linker", "%s: %s bound to %s, which exports it under another library name",
                 module->name.c_str(), NameForLog(symbol).c_str(),
                 it->second.module->name.c_str());
        ++counters.from_game;
        return FromProvider(it->second);
    }
    ++counters.stubs;
    state.stubbed.push_back(module->name + " <- " + NameForLog(symbol) +
                            (symbol.type == Loader::SymbolType::Object ? " (object)" : ""));
    target.resolved = true;
    target.value = symbol.type == Loader::SymbolType::Object
                       ? Thunks::MissingObject(symbol.library, symbol.nid, symbol.size)
                       : Thunks::MissingFunction(symbol.library, symbol.nid);
    return target;
}

void Relocate(Modules::Module* module, Counters& counters) {
    const Loader::ModuleImage& image = module->image;
    std::vector<Target> cache(image.symbols.size());
    std::vector<bool> cached(image.symbols.size(), false);
    const auto target_of = [&](u32 index) -> Target {
        if (index == 0 || index >= image.symbols.size()) {
            return {};
        }
        if (!cached[index]) {
            cache[index] = Resolve(module, index, counters);
            cached[index] = true;
        }
        return cache[index];
    };

    for (const std::vector<Loader::Reloc>* table : {&image.relocations, &image.plt_relocations}) {
        for (const Loader::Reloc& reloc : *table) {
            u64 value = 0;
            switch (reloc.type) {
            case Loader::kRelRelative:
                value = module->base + static_cast<u64>(reloc.addend);
                ++counters.relative;
                break;
            case Loader::kRel64:
                value = target_of(reloc.symbol).value + static_cast<u64>(reloc.addend);
                ++counters.abs64;
                break;
            case Loader::kRelGlobDat:
                value = target_of(reloc.symbol).value;
                ++counters.glob_dat;
                break;
            case Loader::kRelJumpSlot:
                value = target_of(reloc.symbol).value;
                ++counters.jump_slot;
                break;
            case Loader::kRelDtpMod64:
                // Which module's block: the one that defines the symbol, or this module.
                if (const Target target = target_of(reloc.symbol); target.resolved) {
                    value = target.tls_index;
                } else {
                    value = module->tls_index;
                }
                ++counters.tls;
                break;
            case Loader::kRelDtpOff64:
                value = (reloc.symbol != 0 ? target_of(reloc.symbol).value : 0) +
                        static_cast<u64>(reloc.addend);
                ++counters.tls;
                break;
            case Loader::kRelTpOff64: {
                // Offset from the thread pointer: negative, the blocks lie below it.
                const Target target = target_of(reloc.symbol);
                const u32 tls_index = target.resolved ? target.tls_index : module->tls_index;
                const u64 static_offset = Tls::StaticOffset(tls_index);
                if (static_offset == 0) {
                    LOG_ERROR("linker",
                              "%s: relocation at +0x%llx needs a fixed thread-pointer offset, "
                              "but TLS module %u is not part of the start-up layout",
                              module->name.c_str(), reloc.offset, tls_index);
                }
                value = target.value + static_cast<u64>(reloc.addend) - static_offset;
                ++counters.tls;
                break;
            }
            default:
                if (counters.unknown++ == 0) {
                    LOG_ERROR("linker", "%s: relocation type %u at +0x%llx is not supported",
                              module->name.c_str(), reloc.type, reloc.offset);
                }
                continue;
            }
            std::memcpy(reinterpret_cast<void*>(module->base + reloc.offset), &value,
                        sizeof(value));
        }
    }
}

// render_height (a test, docs/dlss.md): the game's renderer takes its sizes from eight 32-bit values
// written in its code (executable of update 1.07, offsets from the image's start): the size setup
// (0x1eff00) stores the render size and the output size, the 2D screen space function stores the
// HUD's space, and the mode toggle (0x1f0be0) loads them again (in base-PS4 mode one pair serves both
// render and output). Each holds 1920 or 1080. All eight are checked before any is written: another
// executable is left as it is. Every buffer, the HUD and the camera follow the new size.
// render_scene_height (a test, docs/dlss.md): only the render size changes; the output size and the
// HUD's space stay 1920x1080, and the game's last pass scales the scene up (as on the PS4 Pro, which
// renders 3200x1800 for a 3840x2160 output). In base-PS4 mode the mode toggle loads the render size
// from the same pair as the output (two cmove from esi/edi): those two become no-ops, and the Pro
// render size they would replace (3200x1800, in eax/edx) becomes the scene size.
bool PatchSceneSize(Modules::Module* module, u32 height) {
    const u32 width = (height * 16 / 9 + 7) & ~7u;
    struct Bytes {
        u64 offset;
        std::vector<u8> was, now;
    };
    const auto le = [](u8 opcode, u32 value) {
        return std::vector<u8>{opcode, static_cast<u8>(value), static_cast<u8>(value >> 8),
                               static_cast<u8>(value >> 16), static_cast<u8>(value >> 24)};
    };
    const std::vector<Bytes> sites = {
        {0x1eff47, {0xC7, 0x43, 0x0C, 0x80, 0x07, 0x00, 0x00}, {0xC7, 0x43, 0x0C, static_cast<u8>(width),
                                                                static_cast<u8>(width >> 8), 0x00, 0x00}}, // render width
        {0x1eff4e, {0xC7, 0x43, 0x10, 0x38, 0x04, 0x00, 0x00}, {0xC7, 0x43, 0x10, static_cast<u8>(height),
                                                                static_cast<u8>(height >> 8), 0x00, 0x00}}, // render height
        {0x1f0d42, le(0xB8, 3200), le(0xB8, width)},       // toggle: mov eax, Pro render width
        {0x1f0d51, le(0xBA, 1800), le(0xBA, height)},      // toggle: mov edx, Pro render height
        {0x1f0d59, {0x0F, 0x44, 0xC6}, {0x0F, 0x1F, 0x00}}, // toggle: cmove eax, esi -> nop
        {0x1f0d5f, {0x0F, 0x44, 0xD7}, {0x0F, 0x1F, 0x00}}, // toggle: cmove edx, edi -> nop
    };
    for (const Bytes& site : sites) {
        if (site.offset + site.was.size() > module->size ||
            std::memcmp(reinterpret_cast<const void*>(module->base + site.offset), site.was.data(), site.was.size()) !=
                0) {
            LOG_WARN("linker", "render_scene_height: eboot.bin+%#llx is not what update 1.07 has there: the game draws "
                               "at its own size", site.offset);
            return false;
        }
    }
    for (const Bytes& site : sites) {
        std::memcpy(reinterpret_cast<void*>(module->base + site.offset), site.now.data(), site.now.size());
    }
    LOG_INFO("linker", "render_scene_height: the scene draws at %ux%u; the picture and the HUD stay at 1920x1080",
             width, height);
    return true;
}

// With DLSS the game's own camera jitter goes (docs/dlss.md, from kam0n4ik's port): CameraJitter
// (eboot.bin+0x472810) works out each frame whether the SMAA T2x runs (a byte at +0xda07f9; the FXAA
// otherwise) and, when it does, shifts the camera by half a pixel in turns. The last step that
// forms that byte, `and al, dl`, becomes `xor al, al`: the byte stays 0, the camera is never
// shifted, and the anti-aliasing pass runs the FXAA. DLSS's own jitter then takes its place.
void PatchGameJitter(Modules::Module* module) {
    constexpr u64 kOffset = 0x472905;
    const u8 was[] = {0xF6, 0xD0, 0x20, 0xD0, 0x88, 0x01}; // not al; and al, dl; mov [rcx], al
    if (kOffset + sizeof(was) - 2 > module->size ||
        std::memcmp(reinterpret_cast<const void*>(module->base + kOffset - 2), was, sizeof(was)) != 0) {
        LOG_WARN("linker", "dlss: eboot.bin+%#llx is not what update 1.07 has there: the game's own camera jitter stays",
                 kOffset);
        return;
    }
    const u8 now[] = {0x30, 0xC0}; // xor al, al
    std::memcpy(reinterpret_cast<void*>(module->base + kOffset), now, sizeof(now));
    LOG_INFO("linker", "dlss: the game's own camera jitter (SMAA T2x) is off; its anti-aliasing pass runs the FXAA");
}

// With DLSS the game's motion pass runs every frame. The pass (eboot.bin+0x193d00) runs when the
// SMAA T2x byte (or another flag) is set; otherwise only while motion blur is on and a skip flag
// is clear. With the T2x byte held at 0 (PatchGameJitter), the cut-scenes, which have no motion
// blur, lost their motion vectors and DLSS with them (21/11/2026, save 04). The first test's jump,
// `jne`, becomes `jmp`: the pass always runs.
void PatchMotionPass(Modules::Module* module) {
    constexpr u64 kOffset = 0x193d58;
    const u8 was[] = {0x0A, 0x08, 0x75, 0x2D}; // or cl, [rax]; jne +0x2d
    if (kOffset + 2 > module->size ||
        std::memcmp(reinterpret_cast<const void*>(module->base + kOffset - 2), was, sizeof(was)) != 0) {
        LOG_WARN("linker", "dlss: eboot.bin+%#llx is not what update 1.07 has there: the motion pass keeps its own "
                           "rule (no DLSS in cut-scenes)", kOffset);
        return;
    }
    const u8 now = 0xEB; // jmp +0x2d
    std::memcpy(reinterpret_cast<void*>(module->base + kOffset), &now, 1);
    LOG_INFO("linker", "dlss: the game's motion pass runs every frame (cut-scenes too)");
}

// With DLSS the game's anti-aliasing pass does no anti-aliasing at all (dlss_skip_fxaa, on by
// default), so DLSS gets the tone-mapped scene as drawn and not softened by the FXAA first (city,
// 26/11/2026: far detail 27% less sharp than 1080 lines with the FXAA, 1% without). The small function
// at eboot.bin+0x1901a0 sets a byte (+0xe86e3d) every frame to "a flag at 0x801D0CBD5 is set and
// the SMAA T2x byte is 0"; with that byte set the pass at +0x1929c0 leaves both the T2x resolve and
// the FXAA out. `and cl, al` becomes `mov cl, al`: with the T2x byte held at 0 (PatchGameJitter) the
// byte is then always 1. This is the game's own path without anti-aliasing: the tone mapping then
// writes straight to the scene's picture. The byte's two other readers (around +0x195880) are in
// code that only runs with that flag set, which it is not here.
std::atomic<u64> g_fxaa_patched{0}; // where PatchGameFxaa wrote, 0: not patched (or put back)
std::atomic<u64> g_fxaa_site{0};    // where PatchGameFxaa wrote, kept when put back (ReapplyGameFxaa)

void PatchGameFxaa(Modules::Module* module) {
    constexpr u64 kOffset = 0x1901ce;
    constexpr u64 kSignatureOffset = kOffset - 3;
    // setne cl; and cl, al; mov [rdx + 0x1eb8d], cl (EU and US 1.07).
    constexpr u8 kWas[] = {0x0F, 0x95, 0xC1, 0x20, 0xC1, 0x88, 0x8A, 0x8D, 0xEB, 0x01, 0x00};
    if (kSignatureOffset + sizeof(kWas) > module->size ||
        std::memcmp(reinterpret_cast<const void*>(module->base + kSignatureOffset), kWas, sizeof(kWas)) != 0) {
        LOG_WARN("linker", "dlss_skip_fxaa: eboot.bin+%#llx is not what update 1.07 has there: the FXAA stays", kOffset);
        return;
    }
    const u8 now[] = {0x88, 0xC1}; // mov cl, al
    std::memcpy(reinterpret_cast<void*>(module->base + kOffset), now, sizeof(now));
    g_fxaa_patched.store(module->base + kOffset, std::memory_order_release);
    g_fxaa_site.store(module->base + kOffset, std::memory_order_release);
    LOG_INFO("linker", "dlss_skip_fxaa: the game's anti-aliasing pass only tone-maps (no FXAA before DLSS)");
}

// The size the game draws its particles at (particle_size: 1 = half, 2 = quarter of the screen's
// size, then made bigger again; 0 = the game's own choice). The particle manager's step at
// eboot.bin+0x3ed6a0 sets the level at [manager+0xca0] each frame: to 0 when the call at its start
// returns true, else up or down from its GPU timers (table 0x800aaa900: 1.0, 0.5, 0.25). In the port
// the level stays 0 (the forest fire, 07/12/2026, read live), where the PS4 may well step up: the
// fire's full-size sprites cost 4.8 ms of the card at 1080 lines. The test's `je` becomes two nops,
// so the level is always set, to this value (the immediate of the `mov` that follows). This also
// overrides the game's own choice of full size: the call before the test returns the byte at
// 0x800e16bb9, and when it is set the game keeps full size (what sets it is not known). The same
// sites another port's speed mode uses (facts, local\analysis\pesquisa-2026-11-14\framemap.txt 7).
void PatchParticleSize(Modules::Module* module) {
    const u32 level = Config::Get().particle_size;
    if (module->name != "eboot.bin" || level == 0) {
        return;
    }
    // Two copies of the step: +0x3ed6a0 (manager in rbx) and +0x3ed7b0 (manager in r12, the one the
    // forest fire runs; called from +0x41bdc2 and +0x41becc).
    struct Site {
        u64 offset;
        std::vector<u8> was;
        size_t immediate;
    };
    const Site sites[] = {
        // je +0xf; mov dword [rbx+0xca0], 0
        {0x3ed6b0, {0x74, 0x0F, 0xC7, 0x83, 0xA0, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 8},
        // je +0x11; mov dword [r12+0xca0], 0
        {0x3ed7e9, {0x74, 0x11, 0x41, 0xC7, 0x84, 0x24, 0xA0, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 10},
    };
    for (const Site& site : sites) {
        if (site.offset + site.was.size() > module->size ||
            std::memcmp(reinterpret_cast<const void*>(module->base + site.offset), site.was.data(), site.was.size()) != 0) {
            LOG_WARN("linker", "particle_size: eboot.bin+%#llx is not what update 1.07 has there: the game chooses the "
                               "particles' size itself", site.offset);
            return;
        }
    }
    for (const Site& site : sites) {
        std::vector<u8> now = site.was;
        now[0] = now[1] = 0x90;
        now[site.immediate] = static_cast<u8>(level);
        std::memcpy(reinterpret_cast<void*>(module->base + site.offset), now.data(), now.size());
    }
    LOG_INFO("linker", "particle_size: the game draws its particles at %s of the screen's size", level == 1 ? "half" : "a quarter");
}

void PatchRenderSize(Modules::Module* module) {
    if (module->name != "eboot.bin") {
        return;
    }
    const u32 scene = Config::Get().render_scene_height & ~7u; // a multiple of 8
    const u32 whole = Config::Get().render_height & ~7u;
    // DLSS runs only where the scene is drawn smaller (PatchSceneSize below): with a size the game
    // does not take, the game keeps its FXAA (twelfth review, R5).
    const bool scene_smaller = (whole == 0 || whole == 1080) && scene != 0 && scene != 1080 && scene >= 360 &&
                               scene <= 2160;
    const bool fsr = Host::Upscaler::InitialFsrMode() != 0;
    const bool native_fsr = fsr && Host::Upscaler::NativeFsr();
    if (Config::Get().dlss_files || (fsr && (scene_smaller || native_fsr))) {
        PatchGameJitter(module);
        PatchMotionPass(module);
        if (Config::Get().dlss_skip_fxaa && (scene_smaller || native_fsr)) {
            PatchGameFxaa(module);
        }
    }
    if ((whole == 0 || whole == 1080) && scene != 0 && scene != 1080) {
        if (scene < 360 || scene > 2160) {
            LOG_WARN("linker", "render_scene_height %u is outside 360..2160: the game draws at its own size", scene);
            return;
        }
        PatchSceneSize(module, scene);
        return;
    }
    const u32 height = whole;
    if (height == 0 || height == 1080) {
        return;
    }
    if (height < 360 || height > 2160) {
        LOG_WARN("linker", "render_height %u is outside 360..2160: the game draws at its own size", height);
        return;
    }
    const u32 width = (height * 16 / 9 + 7) & ~7u; // 16:9, a multiple of 8 (720: 1280)
    // The opcode bytes before each value too (review of 21/11/2026): mov [rbx+disp8], imm32 is
    // C7 43 disp8; mov [r15]/[r12], imm32 is 41 C7 07 / 41 C7 04 24; mov esi/edi, imm32 is BE / BF.
    struct Site {
        u64 offset;
        bool width;
        u8 opcode[4];
        u32 opcode_bytes;
    };
    static constexpr Site kSites[] = {
        {0x1eff4a, true, {0xC7, 0x43, 0x0C}, 3},  {0x1eff51, false, {0xC7, 0x43, 0x10}, 3}, // render size
        {0x1eff57, true, {0xC7, 0x03}, 2},        {0x1eff5e, false, {0xC7, 0x43, 0x04}, 3}, // output size
        {0x1f0403, true, {0x41, 0xC7, 0x04, 0x24}, 4}, {0x1f03fb, false, {0x41, 0xC7, 0x07}, 3}, // 2D space
        {0x1f0d3e, true, {0xBE}, 1},              {0x1f0d4d, false, {0xBF}, 1},              // mode toggle
    };
    for (const Site& site : kSites) {
        u32 found = 0;
        const bool inside = site.offset >= site.opcode_bytes && site.offset + 4 <= module->size;
        if (inside) {
            std::memcpy(&found, reinterpret_cast<const void*>(module->base + site.offset), 4);
        }
        if (!inside || found != (site.width ? 1920u : 1080u) ||
            std::memcmp(reinterpret_cast<const void*>(module->base + site.offset - site.opcode_bytes), site.opcode,
                        site.opcode_bytes) != 0) {
            LOG_WARN("linker", "render_height: eboot.bin+%#llx holds %#x (or other instruction bytes before it), not "
                               "what update 1.07 has there: the game draws at its own size", site.offset, found);
            return;
        }
    }
    for (const Site& site : kSites) {
        const u32 value = site.width ? width : height;
        std::memcpy(reinterpret_cast<void*>(module->base + site.offset), &value, 4);
    }
    LOG_INFO("linker", "render_height: the game draws at %ux%u (render, output and HUD sizes)", width, height);
}

using ClothPoint = std::array<float, 4>;
constexpr u64 kClothSolver = AddrSpace::kImageBase + 0x12c650;
// The cloth's fixed step (cloth_step_hz, 30 by default: owner, 04/12/2026: the dress is smooth
// at 30 frames a second and already too stiff and jumpy at 60, so 60 was the wrong reference).
double ClothTick() {
    static const double tick = 1.0 / static_cast<double>(std::clamp<u32>(Config::Get().cloth_step_hz, 15, 240));
    return tick;
}
constexpr size_t kMaxClothParticles = 512;
using ClothPoints = std::array<ClothPoint, kMaxClothParticles>;

template <typename T>
T ReadClothField(u64 address) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
    return value;
}

struct ClothCall {
    using Solver = ClothPoint*(PS4_ABI*)(u64, const ClothPoint*, u64, const ClothPoint*, u64, u64,
                                               u64, u64, u64, u64, u64, u64, float);
    u64 state;
    const ClothPoint* pose;
    u64 data;
    const ClothPoint* targets;
    u64 volumes, chain_weights, scratch_a, scratch_b, scratch_c, scratch_d, scratch_e, scratch_f;

    ClothPoint* Solve(float step, const ClothPoint* input_pose, const ClothPoint* input_targets) const {
        return reinterpret_cast<Solver>(kClothSolver)(state, input_pose, data, input_targets, volumes, chain_weights,
                                                     scratch_a, scratch_b, scratch_c, scratch_d, scratch_e, scratch_f,
                                                     step);
    }
};

using ClothVector = std::array<double, 3>;

double ClothDot(const ClothVector& a, const ClothVector& b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// The current job builds 0xc0-byte ellipsoids. The four columns at +0x40
// map world coordinates to the unit sphere. The solver tests the XYZ lanes.
struct ClothVolume {
    std::array<ClothPoint, 4> world_to_unit;

    ClothVector ToUnit(const ClothVector& vector, double w) const {
        ClothVector result;
        for (size_t axis = 0; axis < result.size(); ++axis) {
            result[axis] = world_to_unit[0][axis] * vector[0] + world_to_unit[1][axis] * vector[1] +
                           world_to_unit[2][axis] * vector[2] + world_to_unit[3][axis] * w;
        }
        return result;
    }
};
static_assert(sizeof(ClothVolume) == 0x40);

struct ClothContact {
    ClothVector normal{};
    double depth = 0;
};

ClothContact FindClothContact(const ClothVolume& volume, const ClothPoint& point, const ClothPoint& target) {
    const auto local = volume.ToUnit({point[0], point[1], point[2]}, 1);
    const double radius_sq = ClothDot(local, local);
    if (!(radius_sq < 1)) {
        return {};
    }

    // The guest projects along the world-space gradient of |world_to_unit(p)| squared.
    ClothVector normal;
    for (size_t axis = 0; axis < normal.size(); ++axis) {
        const auto& column = volume.world_to_unit[axis];
        normal[axis] = ClothDot(local, {column[0], column[1], column[2]});
    }
    double normal_sq = ClothDot(normal, normal);
    if (normal_sq <= 1e-30) {
        // At the center, use the direction toward the skinned target if it gives one.
        normal = {static_cast<double>(target[0]) - point[0], static_cast<double>(target[1]) - point[1],
                  static_cast<double>(target[2]) - point[2]};
        normal_sq = ClothDot(normal, normal);
        if (!(normal_sq > 1e-30) || !std::isfinite(normal_sq)) {
            normal = {1, 0, 0};
            normal_sq = 1;
        }
    }
    const double length = std::sqrt(normal_sq);
    for (double& axis : normal) {
        axis /= length;
    }

    // Intersect the world-space ray with the ellipsoid. The positive root is
    // the correction distance in game units. Use its rationalized form near contact.
    const auto direction = volume.ToUnit(normal, 0);
    const double a = ClothDot(direction, direction);
    const double b = ClothDot(local, direction);
    const double gap = 1 - radius_sq;
    if (!(a > 0) || !std::isfinite(a)) {
        return {};
    }
    const double root = std::sqrt(b * b + a * gap);
    const double depth = b >= 0 ? gap / (root + b) : (root - b) / a;
    return std::isfinite(depth) ? ClothContact{normal, depth} : ClothContact{};
}

struct ClothCollision {
    u64 volumes, particles;
    s32 volume_count;

    ClothVolume Volume(s32 index) const {
        return ReadClothField<ClothVolume>(volumes + static_cast<u64>(index) * 0xc0 + 0x40);
    }

    float Radius(size_t index) const {
        return ReadClothField<float>(particles + index * 0x30 + 0x10);
    }
};

bool ProjectClothOutput(const ClothCollision& collision, ClothPoint* positions, const ClothPoint* targets,
                        size_t count) {
    bool changed = false;
    for (size_t i = 0; i < count; ++i) {
        if (!(collision.Radius(i) > 0)) {
            continue; // A zero-radius particle is attached to the skinned target.
        }
        // A push out of one volume can enter another. Bound the work for overlapping volumes.
        for (unsigned pass = 0; pass < 4; ++pass) {
            bool moved = false;
            for (s32 volume = 0; volume < collision.volume_count; ++volume) {
                auto& point = positions[i];
                const auto contact = FindClothContact(collision.Volume(volume), point, targets[i]);
                if (!(contact.depth > 0)) {
                    continue;
                }
                // Leave room for rounding back to the game's float world coordinates.
                const float scale = std::max({1.0f, std::abs(point[0]), std::abs(point[1]), std::abs(point[2])});
                const double distance = contact.depth + scale * std::numeric_limits<float>::epsilon();
                ClothPoint projected = point;
                for (size_t axis = 0; axis < contact.normal.size(); ++axis) {
                    projected[axis] = static_cast<float>(point[axis] + distance * contact.normal[axis]);
                }
                if (std::isfinite(projected[0]) && std::isfinite(projected[1]) && std::isfinite(projected[2]) &&
                    (projected[0] != point[0] || projected[1] != point[1] || projected[2] != point[2])) {
                    point = projected;
                    moved = changed = true;
                }
            }
            if (!moved) {
                break;
            }
        }
    }
    return changed;
}

DebugMoment::ClothPenetration MeasureClothPenetration(const ClothCollision& collision, const ClothPoint* positions,
                                                     const ClothPoint* targets, size_t count) {
    DebugMoment::ClothPenetration result;
    for (size_t i = 0; i < count; ++i) {
        double depth = 0;
        for (s32 volume = 0; volume < collision.volume_count; ++volume) {
            depth = std::max(depth, FindClothContact(collision.Volume(volume), positions[i], targets[i]).depth);
        }
        if (depth > 0) {
            ++result.count;
            result.depth_sum += depth;
            result.depth_max = std::max(result.depth_max, depth);
            if (collision.Radius(i) == 0) {
                ++result.pinned;
            } else {
                result.movable_depth_max = std::max(result.movable_depth_max, depth);
            }
        }
    }
    return result;
}

struct ClothHistory {
    u64 particles = 0;
    u32 last_update = 0;
    u32 cadence_samples = 0;
    float average_step = 0;
    double remainder = 0;
    bool fixed = false;
    bool has_pose = false;
    unsigned newest = 0;
    ClothPoint root{};
    ClothPoints targets{};
    std::array<ClothPoints, 2> offsets{};
};

struct ClothHistoryEntry {
    std::shared_ptr<ClothHistory> history;
    u32 last_seen;
};

std::mutex g_cloth_lock;
std::unordered_map<u64, ClothHistoryEntry> g_cloth_history;
u32 g_cloth_last_sweep = 0;
bool g_cloth_fixed_enabled = false; // set by the linker before the guest runs

std::shared_ptr<ClothHistory> FindClothHistory(u64 state, u32 update) noexcept {
    try {
        std::lock_guard lock(g_cloth_lock);
        if (update - g_cloth_last_sweep >= 256) {
            std::erase_if(g_cloth_history, [update](const auto& item) {
                return update - item.second.last_seen >= 256 && item.second.history.use_count() == 1;
            });
            g_cloth_last_sweep = update;
        }
        auto existing = g_cloth_history.find(state);
        if (existing == g_cloth_history.end()) {
            existing = g_cloth_history.emplace(state, ClothHistoryEntry{std::make_shared<ClothHistory>(), update}).first;
        }
        existing->second.last_seen = update;
        return existing->second.history;
    } catch (...) {
        // The game can keep its own cadence if the history allocation fails.
        return {};
    }
}

ClothPoint LerpClothPoint(const ClothPoint& a, const ClothPoint& b, float t) {
    ClothPoint result;
    for (size_t i = 0; i < result.size(); ++i) {
        result[i] = a[i] + t * (b[i] - a[i]);
    }
    return result;
}

void StoreClothOffsets(ClothPoint* offsets, const ClothPoint* solved, const ClothPoint* targets, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        for (size_t axis = 0; axis < 3; ++axis) {
            offsets[i][axis] = solved[i][axis] - targets[i][axis];
        }
        offsets[i][3] = 0;
    }
}

void UpdateClothCadence(ClothHistory& history, u64 data, u32 update, float dt) {
    const u64 particles = ReadClothField<u64>(data + 0x10);
    if (history.particles != particles || history.last_update + 1 != update) {
        history.particles = particles;
        history.cadence_samples = 0;
        history.has_pose = history.fixed = false;
    }
    history.last_update = update;
    const float raw = ReadClothField<float>(AddrSpace::kImageBase + 0xe16290);
    if (VideoOut::EffectiveFlipRate().load(std::memory_order_relaxed) != 0 ||
        !(raw > 0.0f) || !std::isfinite(raw) || !(dt >= 0.0f) || !std::isfinite(dt)) {
        history.cadence_samples = 0;
        history.fixed = false;
        return;
    }
    // Use the unscaled clock for cadence detection so a slow-motion scale cannot activate the fix.
    // Average over several updates to keep 60 Hz scheduling jitter out of the fixed-step path.
    history.average_step = history.cadence_samples == 0 ? raw : std::lerp(history.average_step, raw, 1.0f / 8);
    history.cadence_samples = std::min(history.cadence_samples + 1, 8u);
    history.fixed = history.cadence_samples == 8 &&
                    history.average_step < static_cast<float>(ClothTick()) * (history.fixed ? 0.99f : 0.96f);
}

struct ClothResult {
    ClothPoint* positions;
    u32 solves;
    float step;
    bool fixed;
};

ClothResult StepCloth(const ClothCall& call, float dt, unsigned iteration, unsigned warmup_count) {
    const auto original = [&] { return ClothResult{call.Solve(dt, call.pose, call.targets), 1, dt, false}; };
    if (!g_cloth_fixed_enabled) {
        return original();
    }
    const auto count = static_cast<size_t>(ReadClothField<u32>(call.data + 0x18));
    if (count == 0 || count > kMaxClothParticles) {
        return original();
    }
    const u32 update = ReadClothField<u32>(AddrSpace::kImageBase + 0x1d20384);
    auto entry = FindClothHistory(call.state, update);
    if (!entry) {
        return original();
    }
    auto& history = *entry;
    if (iteration == 0) {
        UpdateClothCadence(history, call.data, update, dt);
    }

    if (!history.fixed || !history.has_pose || warmup_count > 1) {
        // The caller resets both guest position buffers and runs five warm-up solves in one update.
        // Keep that sequence together and seed both interpolation endpoints from its last result.
        const bool fixed_warmup = history.fixed && warmup_count > 1 && dt > 0.0f;
        const float step = fixed_warmup ? static_cast<float>(ClothTick()) : dt;
        auto* result = call.Solve(step, call.pose, call.targets);
        if (iteration + 1 == warmup_count) {
            history.remainder = 0;
            history.root = call.pose[3];
            std::copy_n(call.targets, count, history.targets.begin());
            StoreClothOffsets(history.offsets[0].data(), result, call.targets, count);
            std::copy_n(history.offsets[0].begin(), count, history.offsets[1].begin());
            history.has_pose = true;
        }
        return {result, 1, step, fixed_warmup};
    }

    thread_local ClothPoints temporary;
    history.remainder += dt;
    u32 solves = 0;
    // A hitch can leave debt for a later frame. A paused frame keeps its phase and poses.
    while (dt > 0.0f && history.remainder >= ClothTick() && solves < 2) {
        history.remainder -= ClothTick();
        const float t = static_cast<float>(std::clamp(1.0 - history.remainder / dt, 0.0, 1.0));
        for (size_t i = 0; i < count; ++i) {
            temporary[i] = LerpClothPoint(history.targets[i], call.targets[i], t);
        }
        // The inner solver reads only the root translation here. The ellipsoids were built
        // from the current animation pose and can be newer than this tick's inputs.
        std::array<ClothPoint, 4> pose{};
        pose[3] = LerpClothPoint(history.root, call.pose[3], t);
        const auto* result = call.Solve(static_cast<float>(ClothTick()), pose.data(), temporary.data());
        history.newest ^= 1;
        StoreClothOffsets(history.offsets[history.newest].data(), result, temporary.data(), count);
        ++solves;
    }
    history.root = call.pose[3];
    std::copy_n(call.targets, count, history.targets.begin());
    // The outer function builds the cloth bones from this returned array. Blend only the
    // simulated offset and add the current skin target each update so pinned points follow it.
    const auto& last = history.offsets[history.newest];
    const auto& older = history.offsets[history.newest ^ 1];
    const float alpha = static_cast<float>(std::min(history.remainder / ClothTick(), 1.0));
    for (size_t i = 0; i < count; ++i) {
        const auto offset = LerpClothPoint(older[i], last[i], alpha);
        temporary[i] = {call.targets[i][0] + offset[0], call.targets[i][1] + offset[1],
                        call.targets[i][2] + offset[2], call.targets[i][3]};
    }
    return {temporary.data(), solves, static_cast<float>(ClothTick()), true};
}

PS4_ABI const ClothPoint* ClothSolve(u64 state, const ClothPoint* pose, u64 data, const ClothPoint* targets,
                                    u64 volumes, u64 chain_weights, u64 a, u64 b, u64 c, u64 d, u64 e, u64 f,
                                    float dt, float iteration, float warmup_count) {
    const ClothCall call{state, pose, data, targets, volumes, chain_weights, a, b, c, d, e, f};
    const auto index = static_cast<u32>(iteration);
    const auto loop_count = static_cast<u32>(warmup_count);
    const auto result = StepCloth(call, dt, index, loop_count);
    const bool capture = DebugMoment::IsCapturingClothMotion();
    // Only the ordinary fixed path returns the hook's scratch array.
    const bool project = result.fixed && loop_count == 1 && Config::Get().cloth_output_collision;
    if (capture || project) {
        const auto count = ReadClothField<s32>(data + 0x18);
        const auto volume_count = volumes ? std::max(0, ReadClothField<s32>(data + 0x48)) : 0;
        const auto particles = volume_count > 0 ? ReadClothField<u64>(data + 0x10) : 0;
        const ClothCollision collision{volumes, particles, volume_count};
        DebugMoment::ClothPenetration before, after;
        bool corrected = false;
        if (count > 0 && particles) {
            if (capture) {
                before = MeasureClothPenetration(collision, result.positions, targets, count);
            }
            // As in the guest, a record with no constraint passes skips projection.
            if (project && (ReadClothField<s32>(state + 0x3c) > 0 || ReadClothField<s32>(data + 0x8) > 0)) {
                corrected = ProjectClothOutput(collision, result.positions, targets, count);
            }
            if (capture && corrected) {
                after = MeasureClothPenetration(collision, result.positions, targets, count);
            }
        }
        if (capture) {
            DebugMoment::CaptureClothMotion(result.solves, result.step, result.fixed, targets, result.positions,
                                           index, loop_count, volume_count, before, corrected ? after : before);
        }
    }
    return result.positions;
}

bool PatchClothFixedStep(Modules::Module* module) {
    const auto& config = Config::Get();
    const bool enable = config.cloth_fixed_step && config.vblank_hz > config.cloth_step_hz;
    if (module->name != "eboot.bin" || (!enable && !config.cloth_step_log_at)) {
        return false;
    }
    constexpr u64 kOffset = 0x12ba8d;
    constexpr u8 kCallAndCounter[] = {0xE8, 0xBE, 0x0B, 0, 0, 0x41, 0xFF, 0xC6, 0x44, 0x3B, 0xB5,
                                      0xE4, 0xFE, 0xFF, 0xFF};
    constexpr u8 kResetCount[] = {0x0F, 0xB6, 0x85, 0xC7, 0xFE, 0xFF, 0xFF, 0x8D, 0x04, 0x85,
                                  1, 0, 0, 0, 0x89, 0x85, 0xE4, 0xFE, 0xFF, 0xFF};
    const u64 site = module->base + kOffset;
    if (module->base != AddrSpace::kImageBase || module->size < kOffset + sizeof(kCallAndCounter) ||
        std::memcmp(reinterpret_cast<const void*>(site), kCallAndCounter, sizeof(kCallAndCounter)) != 0 ||
        std::memcmp(reinterpret_cast<const void*>(module->base + 0x12b9e8), kResetCount, sizeof(kResetCount)) != 0) {
        LOG_WARN("linker", "cloth_fixed_step: the solver call or reset loop differs from update 1.07");
        return false;
    }
    // Pass the caller's loop index and trip count in the next two SSE argument registers.
    // The jump retains the original call's stack arguments and return address.
    u8 code[] = {
        0x0F, 0x57, 0xC9,                               // xorps xmm1, xmm1
        0xF3, 0x41, 0x0F, 0x2A, 0xCE,                  // cvtsi2ss xmm1, r14d
        0x0F, 0x57, 0xD2,                               // xorps xmm2, xmm2
        0xF3, 0x0F, 0x2A, 0x95, 0xE4, 0xFE, 0xFF, 0xFF, // cvtsi2ss xmm2, [rbp - 0x11c]
        0xFF, 0x25, 0, 0, 0, 0,                        // jmp qword ptr [rip]
        0, 0, 0, 0, 0, 0, 0, 0,
    };
    const auto entry = reinterpret_cast<u64>(&ClothSolve);
    std::memcpy(code + sizeof(code) - sizeof(entry), &entry, sizeof(entry));
    const u64 stub = AddrSpace::Reserve(module->base + module->size + 64_MB, AddrSpace::kPageSize,
                                       AddrSpace::kPageSize, false);
    const s64 span = static_cast<s64>(stub) - static_cast<s64>(site + 5);
    if (!stub || span < std::numeric_limits<s32>::min() || span > std::numeric_limits<s32>::max() ||
        !AddrSpace::Commit(stub, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kWrite)) {
        if (stub) {
            AddrSpace::Release(stub, AddrSpace::kPageSize);
        }
        LOG_WARN("linker", "cloth_fixed_step: could not allocate the cloth solver stub");
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(stub), code, sizeof(code));
    if (!AddrSpace::Protect(stub, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kExec)) {
        AddrSpace::Release(stub, AddrSpace::kPageSize);
        LOG_WARN("linker", "cloth_fixed_step: could not seal the cloth solver stub");
        return false;
    }
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(stub), sizeof(code));
    const auto displacement = static_cast<s32>(span);
    std::memcpy(reinterpret_cast<void*>(site + 1), &displacement, sizeof(displacement));
    g_cloth_fixed_enabled = enable;
    if (enable) {
        LOG_INFO("linker", "cloth_fixed_step: the cloth is solved %u times a second and its output interpolated",
                 config.cloth_step_hz);
    }
    return enable;
}

// The 1.07 cloth solver retains (1 - stiffness)^(1 / passes) after each isolated link
// correction. Scale that exponent by min(delta * 60, 1) so short updates apply the
// 60 Hz correction over the same elapsed time. The force delta and pass count still
// come from the game. VideoOut rates 1 and 2 select the original lower frame limits.
void PatchClothTimeScale(Modules::Module* module) {
    const auto& config = Config::Get();
    if (module->name != "eboot.bin" || !config.cloth_time_scale || config.vblank_hz <= 60) {
        return;
    }
    constexpr u64 kOffset = 0x12c802;
    constexpr u8 kOriginal[] = {0xC5, 0xAA, 0x5E, 0xC9, 0xC5, 0xFA, 0x11, 0x4D, 0xB4};
    // xmm9 holds delta, xmm10 is 1 and xmm12 is zero. r11, xmm2 and flags are dead here.
    // The x86-64 aligned load of the published flip rate is a relaxed atomic read.
    static_assert(std::atomic<u32>::is_always_lock_free && sizeof(std::atomic<u32>) == sizeof(u32) &&
                  alignof(std::atomic<u32>) >= alignof(u32));
    constexpr size_t kFlipRatePointer = 0x38;
    u8 code[] = {
        0xC5, 0xAA, 0x5E, 0xC9,                         // vdivss xmm1, xmm10, xmm1
        0x4C, 0x8B, 0x1D, 0x2D, 0, 0, 0,                // mov r11, [rip + flip_rate]
        0x41, 0x83, 0x3B, 0,                            // cmp dword ptr [r11], 0
        0x75, 0x18,                                     // jne store
        0xC5, 0xB2, 0x59, 0x15, 0x17, 0, 0, 0,          // vmulss xmm2, xmm9, [rip + rate]
        0xC4, 0xC1, 0x78, 0x2E, 0xD4,                   // vucomiss xmm2, xmm12
        0x76, 0x09,                                     // jbe store
        0xC4, 0xC1, 0x6A, 0x5D, 0xD2,                   // vminss xmm2, xmm2, xmm10
        0xC5, 0xF2, 0x59, 0xCA,                         // vmulss xmm1, xmm1, xmm2
        0xC5, 0xFA, 0x11, 0x4D, 0xB4,                   // store: vmovss [rbp - 0x4c], xmm1
        0xC3, 0x90,                                     // ret; alignment
        0, 0, 0x70, 0x42,                               // rate: 60.0f
        0x0F, 0x1F, 0x40, 0,                            // alignment
        0, 0, 0, 0, 0, 0, 0, 0,                        // flip_rate: address of VideoOut's rate
    };
    static_assert(kFlipRatePointer + sizeof(u64) == sizeof(code));
    const u64 site = module->base + kOffset;
    if (module->size < kOffset + sizeof(kOriginal) ||
        std::memcmp(reinterpret_cast<const void*>(site), kOriginal, sizeof(kOriginal)) != 0) {
        LOG_WARN("linker", "cloth_time_scale: the cloth link exponent differs from update 1.07");
        return;
    }
    const u64 stub = AddrSpace::Reserve(module->base + module->size + 64_MB, AddrSpace::kPageSize,
                                        AddrSpace::kPageSize, false);
    const s64 span = static_cast<s64>(stub) - static_cast<s64>(site + 5);
    if (!stub || span < std::numeric_limits<s32>::min() || span > std::numeric_limits<s32>::max() ||
        !AddrSpace::Commit(stub, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kWrite)) {
        if (stub) {
            AddrSpace::Release(stub, AddrSpace::kPageSize);
        }
        LOG_WARN("linker", "cloth_time_scale: could not allocate the cloth link stub");
        return;
    }
    const auto flip_rate = reinterpret_cast<u64>(&VideoOut::EffectiveFlipRate());
    std::memcpy(code + kFlipRatePointer, &flip_rate, sizeof(flip_rate));
    std::memcpy(reinterpret_cast<void*>(stub), code, sizeof(code));
    if (!AddrSpace::Protect(stub, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kExec)) {
        AddrSpace::Release(stub, AddrSpace::kPageSize);
        LOG_WARN("linker", "cloth_time_scale: could not seal the cloth link stub");
        return;
    }
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(stub), sizeof(code));
    u8 call[sizeof(kOriginal)]{0xE8, 0, 0, 0, 0, 0x90, 0x90, 0x90, 0x90};
    const auto displacement = static_cast<s32>(span);
    std::memcpy(call + 1, &displacement, sizeof(displacement));
    std::memcpy(reinterpret_cast<void*>(site), call, sizeof(call));
    LOG_INFO("linker", "cloth_time_scale: 60 Hz reference for the cloth link correction");
}

constexpr u64 kGraphicsReleaseJump = 0x5a77d;
constexpr u64 kGraphicsReleaseBlock = 0x5a790;

// The allocator has found its block record. A normal block is returned to its arena.
// Small bin slots share a parent record and are not individual picture allocations here.
void PS4_ABI ReleaseGraphicsBlock(u64 arena, const u8* block) noexcept {
    if (block[0x3a] == 1) {
        u64 address = 0, bytes = 0;
        std::memcpy(&address, block + 0x28, sizeof(address));
        std::memcpy(&bytes, block + 0x30, sizeof(bytes));
        Gpu::NotePictureRelease(address, bytes);
    }
    const auto release = reinterpret_cast<void(PS4_ABI*)(u64, const u8*)>(
        AddrSpace::kImageBase + kGraphicsReleaseBlock);
    release(arena, block);
}

void PatchGraphicsRelease(Modules::Module* module) {
    const auto& config = Config::Get();
    if (module->name != "eboot.bin" || !config.gpu_view || !config.forget_freed_pictures) {
        return;
    }
    constexpr u8 kBlockBranch[] = {0x0F, 0xB6, 0xC0, 0x83, 0xF8, 0x02, 0x0F, 0x85, 0x3F, 0x01, 0, 0};
    constexpr u8 kJump[] = {0xE9, 0x0E, 0, 0, 0};
    constexpr u8 kEntry[] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x50};
    const u64 site = module->base + kGraphicsReleaseJump;
    if (module->base != AddrSpace::kImageBase || module->size < kGraphicsReleaseBlock + sizeof(kEntry) ||
        std::memcmp(reinterpret_cast<const void*>(module->base + 0x5a632), kBlockBranch, sizeof(kBlockBranch)) != 0 ||
        std::memcmp(reinterpret_cast<const void*>(site), kJump, sizeof(kJump)) != 0 ||
        std::memcmp(reinterpret_cast<const void*>(module->base + kGraphicsReleaseBlock), kEntry, sizeof(kEntry)) != 0) {
        LOG_WARN("linker", "forget_freed_pictures: the graphics release differs from update 1.07");
        return;
    }
    // Keep both PS4 arguments and the original caller's return address across the near jump.
    u8 code[] = {0xFF, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}; // jmp [rip], then the address
    const auto entry = reinterpret_cast<u64>(&ReleaseGraphicsBlock);
    std::memcpy(code + 6, &entry, sizeof(entry));
    const u64 stub = AddrSpace::Reserve(module->base + module->size + 64_MB, AddrSpace::kPageSize,
                                       AddrSpace::kPageSize, false);
    const s64 span = static_cast<s64>(stub) - static_cast<s64>(site + sizeof(kJump));
    if (!stub || span < std::numeric_limits<s32>::min() || span > std::numeric_limits<s32>::max() ||
        !AddrSpace::Commit(stub, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kWrite)) {
        if (stub) {
            AddrSpace::Release(stub, AddrSpace::kPageSize);
        }
        LOG_WARN("linker", "forget_freed_pictures: could not allocate the graphics release stub");
        return;
    }
    std::memcpy(reinterpret_cast<void*>(stub), code, sizeof(code));
    if (!AddrSpace::Protect(stub, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kExec)) {
        AddrSpace::Release(stub, AddrSpace::kPageSize);
        LOG_WARN("linker", "forget_freed_pictures: could not seal the graphics release stub");
        return;
    }
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(stub), sizeof(code));
    const auto displacement = static_cast<s32>(span);
    std::memcpy(reinterpret_cast<void*>(site + 1), &displacement, sizeof(displacement));
    LOG_INFO("linker", "forget_freed_pictures: graphics block release hook installed at %#llx", site);
}

// ---- The game's mid-frame wait for its particle compute (particle_wait_log, particle_late_read) ----
// Main loop (eboot.bin+0x29c8d0), on both its paths (a positive time step or paused, they join at
// +0x29cc03 and nothing branches around the three calls below):
//   +0x29cc9e call 0x3ee7d0  particle update: fills the compute arena, kicks the chain on the particle
//                            compute queue (0x1691e0 at +0x3ef10d), flips the arena half ([obj+0x28])
//   +0x29cd1e call 0x3edef0  waits (call 0x1695e0 at +0x3edf1a: "wait A"), then reads the results of
//                            every emitter (0x3f3ed0; may submit the particle-light copies, +0x3f4036)
//                            and hands the rest to job workers ([obj+0x2f8])
//   +0x29cd56 call 0x3ee470  joins the jobs at [obj+0x140], [obj+0x100] and [obj+0x2f8], then jumps
//                            to 0x1695e0 at +0x3ee4e7 ("wait B")
// 0x1695e0 snapshots the queue's generation ([Q+0x1b88], Q = 0x807d3cf10) and spins in 50 us rounds
// until the queue's label reaches it: it waits for everything submitted to that queue so far.
// These are the only callers of 0x3edef0, 0x3ee470 and 0x1695e0 (local disassembly), all on the
// game's main thread, so the counters below need no lock.
// particle_late_read is the fact shipped by other ports ("the particle results are consumed at the
// start of the next frame", local\handoff\research\ports-2026-12\04-particle-late-read-check.md),
// written here as our own call hook: 0x3edef0 and 0x3ee470 run just before the next 0x3ee7d0
// (still before it flips the arena half), the mid-frame 0x3edef0 call goes, the 0x3ee470 at
// +0x29cd56 stays.
constexpr u64 kParticleUpdate = 0x3ee7d0;
constexpr u64 kParticleReadA = 0x3edef0;
constexpr u64 kParticleJoinB = 0x3ee470;
constexpr u64 kParticleWait = 0x1695e0;

enum ParticlePart : int { kPartA, kPartB, kPartALate, kPartBLate, kParticleParts };

struct ParticleSum {
    double total = 0, max = 0;
    u32 frames = 0; // frames in which this part ran
    void Add(double ms) {
        total += ms;
        max = std::max(max, ms);
        ++frames;
    }
};

// Only the game's main thread reads or writes this (see above).
struct ParticleWaits {
    bool log = false;
    bool late = false;
    bool updated_once = false; // 0x3ee7d0 has run once (particle_late_read)
    double ms_per_tick = 0;
    int part = -1; // the part whose call is running, -1: none
    double frame_whole[kParticleParts]{}, frame_wait[kParticleParts]{}, frame_other = 0;
    bool frame_seen[kParticleParts]{};
    ParticleSum whole[kParticleParts], wait[kParticleParts], other;
    u32 frames = 0;
    s64 window_start = 0;
} g_particles;

s64 ParticleNow() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}

double ParticleMs(s64 begin) {
    return static_cast<double>(ParticleNow() - begin) * g_particles.ms_per_tick;
}

void CallGame(u64 offset, u64 object) {
    reinterpret_cast<void(PS4_ABI*)(u64)>(AddrSpace::kImageBase + offset)(object);
}

// Times a whole call of 0x3edef0 or 0x3ee470: the wait inside plus the read-back work around it.
void TimedParticleCall(ParticlePart part, u64 offset, u64 object) {
    auto& p = g_particles;
    const int outer = p.part;
    p.part = part;
    const s64 begin = ParticleNow();
    CallGame(offset, object);
    p.frame_whole[part] += ParticleMs(begin);
    p.frame_seen[part] = true;
    p.part = outer;
}

void CloseParticleFrame() {
    auto& p = g_particles;
    for (int i = 0; i < kParticleParts; ++i) {
        if (p.frame_seen[i]) {
            p.whole[i].Add(p.frame_whole[i]);
            p.wait[i].Add(p.frame_wait[i]);
        }
        p.frame_whole[i] = p.frame_wait[i] = 0;
        p.frame_seen[i] = false;
    }
    if (p.frame_other > 0) {
        p.other.Add(p.frame_other);
        p.frame_other = 0;
    }
    ++p.frames;
    const s64 now = ParticleNow();
    if (p.window_start == 0) {
        p.window_start = now;
        return;
    }
    if (static_cast<double>(now - p.window_start) * p.ms_per_tick < 5000.0) {
        return;
    }
    // Means are per counted frame (a part that did not run in a frame counts 0 there).
    static const char* const kNames[kParticleParts] = {"A", "B", "A late", "B late"};
    std::string line;
    char text[160];
    for (int i = 0; i < kParticleParts; ++i) {
        if (p.whole[i].frames == 0) {
            continue;
        }
        std::snprintf(text, sizeof(text), "; %s %.3f/%.3f ms (wait %.3f/%.3f)", kNames[i],
                      p.whole[i].total / p.frames, p.whole[i].max, p.wait[i].total / p.frames, p.wait[i].max);
        line += text;
    }
    std::snprintf(text, sizeof(text), "; other wait %.3f/%.3f ms", p.other.total / p.frames, p.other.max);
    line += text;
    // The particle manager (eboot data 0x7d3eb10, update 1.07, EU and US alike) keeps at +0xca0 the size
    // the game draws its particles at (0 full, then half, quarter), chosen from its GPU timers; the word
    // at 0x7d3cea8 counts the frames the step ran (other ports' notes called it a hysteresis; read only, 07/12/2026).
    const u32 size_level = *reinterpret_cast<const volatile u32*>(AddrSpace::kImageBase + 0x7d3eb10 + 0xca0);
    const u32 step_frames = *reinterpret_cast<const volatile u32*>(AddrSpace::kImageBase + 0x7d3cea8);
    std::snprintf(text, sizeof(text), "; particle size level %u (word at +0x7d3cea8: %#x)", size_level, step_frames);
    line += text;
    LOG_INFO("game.particles", "particle waits, mean/max per frame over %u frames (late read %s)%s", p.frames,
             p.late ? "on" : "off", line.c_str());
    for (int i = 0; i < kParticleParts; ++i) {
        p.whole[i] = p.wait[i] = {};
    }
    p.other = {};
    p.frames = 0;
    p.window_start = now;
}

// Called in place of 0x1695e0 at +0x3edf1a (call) and +0x3ee4e7 (tail jump: returns to the caller
// of 0x3ee470, whose frame is already gone; the stack is as at a function's entry).
PS4_ABI void TimedParticleWait(u64 queue) {
    auto& p = g_particles;
    const s64 begin = ParticleNow();
    CallGame(kParticleWait, queue);
    const double ms = ParticleMs(begin);
    if (p.part == kPartA) {
        Gpu::RingTimelineWait(begin, ParticleNow()); // particle_timeline
    }
    if (p.part >= 0) {
        p.frame_wait[p.part] += ms;
    } else {
        p.frame_other += ms;
    }
}

// In place of `call 0x3edef0` at +0x29cd1e (particle_wait_log without particle_late_read).
PS4_ABI void TimedParticleReadA(u64 object) {
    TimedParticleCall(kPartA, kParticleReadA, object);
}

// In place of `call 0x3ee470` at +0x29cd56. The last particle call of a loop pass: closes the frame.
PS4_ABI void TimedParticleJoinB(u64 object) {
    TimedParticleCall(kPartB, kParticleJoinB, object);
    CloseParticleFrame();
}

// In place of `call 0x3ee7d0` at +0x29cc9e (particle_late_read). The main loop passes the particle
// object in rdi and [0x800f1bcd0+0x1dca0] in rsi (0x3ee7d0 overwrites rsi before reading it, but
// rsi, rdx and rcx are passed on as they came). The call sequence before the first 0x3ee7d0 is
// skipped: 0x3edef0 would then read emitter results that no chain has written (see the docs,
// docs/game-and-port-together.md "The particle wait").
PS4_ABI void ParticleLateRead(u64 object, u64 rsi, u64 rdx, u64 rcx) {
    auto& p = g_particles;
    if (p.updated_once) {
        if (p.log) {
            TimedParticleCall(kPartALate, kParticleReadA, object);
            TimedParticleCall(kPartBLate, kParticleJoinB, object);
        } else {
            CallGame(kParticleReadA, object);
            CallGame(kParticleJoinB, object);
        }
    }
    reinterpret_cast<void(PS4_ABI*)(u64, u64, u64, u64)>(AddrSpace::kImageBase + kParticleUpdate)(object, rsi, rdx,
                                                                                                 rcx);
    p.updated_once = true;
}

void PatchParticleWaits(Modules::Module* module) {
    const auto& config = Config::Get();
    const bool log = config.particle_wait_log;
    const bool late = config.particle_late_read;
    if (module->name != "eboot.bin" || (!log && !late)) {
        return;
    }
    const char* const name = late ? "particle_late_read" : "particle_wait_log";
    struct Check {
        u64 offset;
        std::vector<u8> bytes;
    };
    // Update 1.07 (EU and US). Each call site with the instructions that set up its arguments, and
    // the entries of the four functions called by address from the port.
    const Check checks[] = {
        // lea rax,[rip+..] (0x800f1bcd0); lea rdi,[rip+..] (0x807d3eb10); mov rsi,[rax+0x1dca0]; call 0x3ee7d0
        {0x29cc89, {0x48, 0x8D, 0x05, 0x40, 0xF0, 0xC7, 0x00, 0x48, 0x8D, 0x3D, 0x79, 0x1E, 0xAA, 0x07, 0x48,
                    0x8B, 0xB0, 0xA0, 0xDC, 0x01, 0x00, 0xE8, 0x2D, 0x1B, 0x15, 0x00}},
        // lea rbx,[rip+..] (0x807d3eb10); mov rdi,rbx; call 0x3edef0
        {0x29cd14, {0x48, 0x8D, 0x1D, 0xF5, 0x1D, 0xAA, 0x07, 0x48, 0x89, 0xDF, 0xE8, 0xCD, 0x11, 0x15, 0x00}},
        // mov rdi,rbx; call 0x3ee470
        {0x29cd53, {0x48, 0x89, 0xDF, 0xE8, 0x15, 0x17, 0x15, 0x00}},
        // mov r14,rdi; lea rdi,[rip+..] (0x807d3cf10); mov rax,[r12]; mov [rbp-0x30],rax; call 0x1695e0
        {0x3edf08, {0x49, 0x89, 0xFE, 0x48, 0x8D, 0x3D, 0xFE, 0xEF, 0x94, 0x07, 0x49, 0x8B, 0x04, 0x24, 0x48, 0x89,
                    0x45, 0xD0, 0xE8, 0xC1, 0xB6, 0xD7, 0xFF}},
        // lea rdi,[rip+..] (0x807d3cf10); add rsp,8; pop rbx; pop rbp; jmp 0x1695e0
        {0x3ee4da, {0x48, 0x8D, 0x3D, 0x2F, 0xEA, 0x94, 0x07, 0x48, 0x83, 0xC4, 0x08, 0x5B, 0x5D, 0xE9, 0xF4, 0xB0,
                    0xD7, 0xFF}},
        {kParticleUpdate, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56}},
        {kParticleReadA, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56}},
        {kParticleJoinB, {0x55, 0x48, 0x89, 0xE5, 0x53, 0x50, 0x48, 0x89}},
        {kParticleWait, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56}},
    };
    if (module->base != AddrSpace::kImageBase) {
        LOG_WARN("linker", "%s: the program is not at its usual address: the particle calls stay as they are", name);
        return;
    }
    for (const Check& check : checks) {
        if (check.offset + check.bytes.size() > module->size ||
            std::memcmp(reinterpret_cast<const void*>(module->base + check.offset), check.bytes.data(),
                        check.bytes.size()) != 0) {
            LOG_WARN("linker", "%s: eboot.bin+%#llx is not what update 1.07 has there: the particle calls stay as "
                               "they are", name, check.offset);
            return;
        }
    }
    // Sites whose call (E8) or jump (E9) is pointed at a port function; the opcode stays.
    struct Hook {
        u64 offset;
        u64 entry;
    };
    std::vector<Hook> hooks;
    if (late) {
        hooks.push_back({0x29cc9e, reinterpret_cast<u64>(&ParticleLateRead)});
    } else {
        hooks.push_back({0x29cd1e, reinterpret_cast<u64>(&TimedParticleReadA)});
    }
    if (log) {
        hooks.push_back({0x29cd56, reinterpret_cast<u64>(&TimedParticleJoinB)});
        hooks.push_back({0x3edf1a, reinterpret_cast<u64>(&TimedParticleWait)});
        hooks.push_back({0x3ee4e7, reinterpret_cast<u64>(&TimedParticleWait)});
    }
    constexpr u64 kEntryBytes = 16; // jmp qword ptr [rip]; the address; 2 bytes of padding
    const u64 stub = AddrSpace::Reserve(module->base + module->size + 64_MB, AddrSpace::kPageSize,
                                        AddrSpace::kPageSize, false);
    bool reachable = stub != 0;
    for (const Hook& hook : hooks) {
        const s64 span = static_cast<s64>(stub + kEntryBytes * (&hook - hooks.data())) -
                         static_cast<s64>(module->base + hook.offset + 5);
        reachable = reachable && span >= std::numeric_limits<s32>::min() && span <= std::numeric_limits<s32>::max();
    }
    if (!reachable || !AddrSpace::Commit(stub, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kWrite)) {
        if (stub) {
            AddrSpace::Release(stub, AddrSpace::kPageSize);
        }
        LOG_WARN("linker", "%s: could not allocate the particle call stubs", name);
        return;
    }
    for (size_t i = 0; i < hooks.size(); ++i) {
        u8 code[kEntryBytes] = {0xFF, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xCC, 0xCC};
        std::memcpy(code + 6, &hooks[i].entry, sizeof(u64));
        std::memcpy(reinterpret_cast<void*>(stub + kEntryBytes * i), code, sizeof(code));
    }
    if (!AddrSpace::Protect(stub, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kExec)) {
        AddrSpace::Release(stub, AddrSpace::kPageSize);
        LOG_WARN("linker", "%s: could not seal the particle call stubs", name);
        return;
    }
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(stub), kEntryBytes * hooks.size());
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    g_particles.ms_per_tick = 1000.0 / static_cast<double>(frequency.QuadPart);
    g_particles.log = log;
    g_particles.late = late;
    for (size_t i = 0; i < hooks.size(); ++i) {
        const u64 site = module->base + hooks[i].offset;
        const auto displacement = static_cast<s32>(static_cast<s64>(stub + kEntryBytes * i) -
                                                   static_cast<s64>(site + 5));
        std::memcpy(reinterpret_cast<void*>(site + 1), &displacement, sizeof(displacement));
    }
    if (late) {
        const u8 nop5[] = {0x0F, 0x1F, 0x44, 0x00, 0x00}; // the mid-frame `call 0x3edef0` goes
        std::memcpy(reinterpret_cast<void*>(module->base + 0x29cd1e), nop5, sizeof(nop5));
        LOG_INFO("linker", "particle_late_read: the particle results are read at the start of the next frame "
                           "(0x3edef0 and 0x3ee470 before 0x3ee7d0; the mid-frame wait at +0x29cd1e is gone)");
    }
    if (log) {
        LOG_INFO("game.particles", "particle_wait_log: timing the particle calls of the main loop (A: 0x3edef0, "
                                   "B: 0x3ee470, and the wait 0x1695e0 inside each), one line every 5 s");
    }
}

// ---- gpu_overlap_log: where the game's main thread stands blocked waiting for the GPU ----
// SubmitFrame (eboot.bin+0x1f1e30), update 1.07, after sceGnmSubmitDone:
//   +0x1f2700 mov edi,50; call 0x53b2b0    the sleep of the loop that waits for the previous frame's
//   +0x1f270a ... +0x1f2716 cmp [rcx+8*rax],rbx; jl +0x1f2700   end-of-pipe label (storage reuse)
//   +0x1f27f0 mov edi,50; call 0x53b2b0    the sleep of the loop that waits while more flips than
//   +0x1f27fa ... call sceVideoOutIsFlipPending                 allowed are not shown yet
// 0x53b2b0 sleeps edi microseconds (sceKernelUsleep above 500). Both loops test before their first
// sleep, so the time in these sleeps is the time the loop waited. The particle waits are the two
// places PatchParticleWaits times (0x1695e0 inside 0x3edef0 and at the end of 0x3ee470); they are
// hooked here only when particle_wait_log does not hold them. Runs after PatchParticleWaits, whose
// byte checks cover those sites.
constexpr u64 kGameSleep = 0x53b2b0;

s64 OverlapNow() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}

u64 TimedGameSleep(Gpu::GameWait where, u64 microseconds) {
    const s64 begin = OverlapNow();
    const u64 result = reinterpret_cast<u64(PS4_ABI*)(u64)>(AddrSpace::kImageBase + kGameSleep)(microseconds);
    Gpu::NoteGameWait(where, static_cast<u64>(OverlapNow() - begin));
    return result;
}

void TimedOverlapParticleWait(Gpu::GameWait where, u64 queue) {
    const s64 begin = OverlapNow();
    reinterpret_cast<void(PS4_ABI*)(u64)>(AddrSpace::kImageBase + kParticleWait)(queue);
    Gpu::NoteGameWait(where, static_cast<u64>(OverlapNow() - begin));
}

// In place of `call 0x53b2b0` at +0x1f2705 and +0x1f27f5.
PS4_ABI u64 OverlapFrameLabelSleep(u64 microseconds) {
    return TimedGameSleep(Gpu::GameWait::kFrameLabel, microseconds);
}
PS4_ABI u64 OverlapFlipPendingSleep(u64 microseconds) {
    return TimedGameSleep(Gpu::GameWait::kFlipPending, microseconds);
}
// In place of `call 0x1695e0` at +0x3edf1a (wait A) and `jmp 0x1695e0` at +0x3ee4e7 (wait B: a tail
// jump, so this returns to the caller of 0x3ee470).
PS4_ABI void OverlapParticleWaitA(u64 queue) {
    TimedOverlapParticleWait(Gpu::GameWait::kParticleA, queue);
}
PS4_ABI void OverlapParticleWaitB(u64 queue) {
    TimedOverlapParticleWait(Gpu::GameWait::kParticleB, queue);
}

void PatchOverlapWaits(Modules::Module* module) {
    const auto& config = Config::Get();
    if (module->name != "eboot.bin" || !config.gpu_overlap_log) {
        return;
    }
    struct Check {
        u64 offset;
        std::vector<u8> bytes;
    };
    const bool particles = !config.particle_wait_log;
    std::vector<Check> checks = {
        // mov edi,50; call 0x53b2b0; mov rcx,[r13]; movsxd rax,[r12+0x124]; cmp [rcx+8*rax],rbx; jl -0x1c
        {0x1f2700, {0xBF, 0x32, 0x00, 0x00, 0x00, 0xE8, 0xA6, 0x8B, 0x34, 0x00, 0x49, 0x8B, 0x4D, 0x00, 0x49, 0x63,
                    0x84, 0x24, 0x24, 0x01, 0x00, 0x00, 0x48, 0x39, 0x1C, 0xC1, 0x7C, 0xE4}},
        // mov edi,50; call 0x53b2b0; mov edi,[r12+0x14]; call sceVideoOutIsFlipPending
        {0x1f27f0, {0xBF, 0x32, 0x00, 0x00, 0x00, 0xE8, 0xB6, 0x8A, 0x34, 0x00, 0x41, 0x8B, 0x7C, 0x24, 0x14, 0xE8}},
        // push rbp; mov rbp,rsp; push rbx; push rax; mov ebx,edi
        {kGameSleep, {0x55, 0x48, 0x89, 0xE5, 0x53, 0x50, 0x89, 0xFB}},
    };
    if (particles) {
        // as in PatchParticleWaits: the call of 0x1695e0 in 0x3edef0, the jump to it at the end of 0x3ee470
        checks.push_back({0x3edf08, {0x49, 0x89, 0xFE, 0x48, 0x8D, 0x3D, 0xFE, 0xEF, 0x94, 0x07, 0x49, 0x8B, 0x04,
                                     0x24, 0x48, 0x89, 0x45, 0xD0, 0xE8, 0xC1, 0xB6, 0xD7, 0xFF}});
        checks.push_back({0x3ee4da, {0x48, 0x8D, 0x3D, 0x2F, 0xEA, 0x94, 0x07, 0x48, 0x83, 0xC4, 0x08, 0x5B, 0x5D,
                                     0xE9, 0xF4, 0xB0, 0xD7, 0xFF}});
        checks.push_back({kParticleWait, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56}});
    }
    if (module->base != AddrSpace::kImageBase) {
        LOG_WARN("linker", "gpu_overlap_log: the program is not at its usual address: nothing is timed");
        return;
    }
    for (const Check& check : checks) {
        if (check.offset + check.bytes.size() > module->size ||
            std::memcmp(reinterpret_cast<const void*>(module->base + check.offset), check.bytes.data(),
                        check.bytes.size()) != 0) {
            LOG_WARN("linker", "gpu_overlap_log: eboot.bin+%#llx is not what update 1.07 has there: nothing is timed",
                     check.offset);
            return;
        }
    }
    struct Hook {
        u64 offset; // a call (E8) or jump (E9) whose target becomes a port function
        u64 entry;
    };
    std::vector<Hook> hooks = {{0x1f2705, reinterpret_cast<u64>(&OverlapFrameLabelSleep)},
                               {0x1f27f5, reinterpret_cast<u64>(&OverlapFlipPendingSleep)}};
    if (particles) {
        hooks.push_back({0x3edf1a, reinterpret_cast<u64>(&OverlapParticleWaitA)});
        hooks.push_back({0x3ee4e7, reinterpret_cast<u64>(&OverlapParticleWaitB)});
    }
    constexpr u64 kEntryBytes = 16; // jmp qword ptr [rip]; the address; 2 bytes of padding
    const u64 stub = AddrSpace::Reserve(module->base + module->size + 64_MB, AddrSpace::kPageSize,
                                        AddrSpace::kPageSize, false);
    bool reachable = stub != 0;
    for (size_t i = 0; i < hooks.size(); ++i) {
        const s64 span = static_cast<s64>(stub + kEntryBytes * i) - static_cast<s64>(module->base + hooks[i].offset + 5);
        reachable = reachable && span >= std::numeric_limits<s32>::min() && span <= std::numeric_limits<s32>::max();
    }
    if (!reachable || !AddrSpace::Commit(stub, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kWrite)) {
        if (stub) {
            AddrSpace::Release(stub, AddrSpace::kPageSize);
        }
        LOG_WARN("linker", "gpu_overlap_log: could not allocate the call stubs");
        return;
    }
    for (size_t i = 0; i < hooks.size(); ++i) {
        u8 code[kEntryBytes] = {0xFF, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xCC, 0xCC};
        std::memcpy(code + 6, &hooks[i].entry, sizeof(u64));
        std::memcpy(reinterpret_cast<void*>(stub + kEntryBytes * i), code, sizeof(code));
    }
    if (!AddrSpace::Protect(stub, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kExec)) {
        AddrSpace::Release(stub, AddrSpace::kPageSize);
        LOG_WARN("linker", "gpu_overlap_log: could not seal the call stubs");
        return;
    }
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(stub), kEntryBytes * hooks.size());
    for (size_t i = 0; i < hooks.size(); ++i) {
        const u64 site = module->base + hooks[i].offset;
        const auto displacement = static_cast<s32>(static_cast<s64>(stub + kEntryBytes * i) -
                                                   static_cast<s64>(site + 5));
        std::memcpy(reinterpret_cast<void*>(site + 1), &displacement, sizeof(displacement));
    }
    Gpu::SetParticleWaitsTimed(particles);
    LOG_INFO("gpu.overlap", "gpu_overlap_log: timing the game's waits for the GPU (frame label +0x1f2716, flip "
                            "pending +0x1f27f5%s), one line every ~5 s",
             particles ? ", particle waits A and B" : "; the particle waits are particle_wait_log's");
}

// Rewrites the thread-pointer loads in the code and gives every segment its final access rights.
bool Seal(Modules::Module* module, Counters& counters, std::string* error) {
    for (const Loader::Segment& segment : module->image.segments) {
        if ((segment.flags & Loader::kPfExec) != 0 && segment.filesz != 0) {
            counters.tp_loads += Tls::PatchCode(
                reinterpret_cast<u8*>(module->base + segment.vaddr), segment.filesz);
        }
    }
    PatchRenderSize(module);
    PatchParticleSize(module);
    PatchGraphicsRelease(module);
    PatchParticleWaits(module);
    PatchOverlapWaits(module); // after PatchParticleWaits: it checks the bytes of two of these sites
    CameraTiming::Install(*module);
    if (!PatchClothFixedStep(module)) {
        PatchClothTimeScale(module);
    }
    for (const Loader::Segment& segment : module->image.segments) {
        const u64 begin = AlignDown(module->base + segment.vaddr, AddrSpace::kPageSize);
        const u64 end = AlignUp(module->base + segment.vaddr + segment.memsz, AddrSpace::kPageSize);
        if (end > begin && !AddrSpace::Protect(begin, end - begin, ProtectionOf(segment))) {
            *error = module->name + ": cannot set the access rights of the segment at +0x" +
                     std::to_string(segment.vaddr);
            return false;
        }
    }
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(module->base),
                          module->size);
    return true;
}

bool Link(Modules::Module* module, std::string* error) {
    Counters counters;
    Relocate(module, counters);
    if (!Seal(module, counters, error)) {
        return false;
    }
    LOG_INFO("linker",
             "%s linked: relocations %u relative, %u absolute, %u GOT, %u PLT, %u TLS, %u "
             "unsupported; imports %u from game modules, %u from this program, %u stubs; %u "
             "thread-pointer loads rewritten",
             module->name.c_str(), counters.relative, counters.abs64, counters.glob_dat,
             counters.jump_slot, counters.tls, counters.unknown, counters.from_game,
             counters.from_hle, counters.stubs, counters.tp_loads);
    return counters.unknown == 0;
}

// Libraries before the modules that need them.
void StartOrder(Modules::Module* module, std::unordered_set<Modules::Module*>& seen,
                std::vector<Modules::Module*>& order) {
    if (!seen.insert(module).second) {
        return;
    }
    for (const std::string& needed : module->image.needed_files) {
        if (Modules::Module* dependency = Modules::ByName(needed)) {
            StartOrder(dependency, seen, order);
        }
    }
    order.push_back(module);
}

struct EntryArguments {
    s32 argc;
    u32 padding;
    const char* argv[3];
};

PS4_ABI void AtExitFromEntry() {
    LOG_INFO("linker", "the exit function handed to the game's entry point was called");
}

} // namespace

bool LoadGame(std::string* error) {
    State& state = GetState();
    std::lock_guard guard(state.lock);
    std::string local_error;
    if (error == nullptr) {
        error = &local_error;
    }

    const std::wstring executable = FindGameFile(L"eboot.bin");
    if (executable.empty()) {
        *error = "eboot.bin not found in game_patch_dir nor game_base_dir (see local\\ssn.cfg)";
        return false;
    }

    // The executable, then every library it (or a library it loads) names that the game ships.
    // Names the game does not ship are system libraries: their functions come from Hle.
    std::vector<Modules::Module*> loaded;
    std::unordered_set<std::string> seen_names;
    std::vector<std::wstring> queue{executable};
    u32 system_libraries = 0;
    bool debug_image = false;
    while (!queue.empty()) {
        const std::wstring path = queue.front();
        queue.erase(queue.begin());
        Loader::ModuleImage image;
        if (!Loader::LoadModuleImage(path, &image, error)) {
            *error = Utf8::FromWide(path) + ": " + *error;
            return false;
        }
        LOG_INFO("linker", "read %s", Utf8::FromWide(path).c_str());
        if (loaded.empty()) {
            debug_image = DebugMoment::IsSupportedImage(image.file.data(), image.file.size());
        }
        const std::vector<std::string> needed = image.needed_files;
        Modules::Module* module = MapModule(std::move(image), error);
        if (module == nullptr) {
            return false;
        }
        loaded.push_back(module);
        for (const std::string& name : needed) {
            if (!seen_names.insert(name).second) {
                continue;
            }
            const std::wstring found = FindGameFile(L"sce_module\\" + Widen(name));
            if (found.empty()) {
                ++system_libraries;
                LOG_DEBUG("linker", "%s is a system library (provided by this program)",
                          name.c_str());
            } else {
                queue.push_back(found);
            }
        }
    }

    for (Modules::Module* module : loaded) {
        if (!Link(module, error)) {
            if (error->empty()) {
                *error = module->name + ": unsupported relocations";
            }
            return false;
        }
    }
    DebugMoment::Install(debug_image);
    Host::Upscaler::SetCameraImageSupported(debug_image && loaded.front()->base == AddrSpace::kImageBase);

    const bool list = Config::Get().load_only;
    LOG_INFO("linker", "%zu game modules loaded, %u system libraries named, %zu imports got stubs",
             loaded.size(), system_libraries, state.stubbed.size());
    for (const std::string& line : state.stubbed) {
        if (list) {
            LOG_INFO("linker", "  stub: %s", line.c_str());
        } else {
            LOG_DEBUG("linker", "  stub: %s", line.c_str());
        }
    }
    return true;
}

s32 StartModule(Modules::Module* m, u64 args, const void* argp) {
    if (m == nullptr) {
        return -1;
    }
    if (m->init == 0) {
        m->started = true;
        return 0;
    }
    using StartRoutine = PS4_ABI s32 (*)(u64, const void*, void*);
    LOG_INFO("linker", "starting %s (start routine at %s)", m->name.c_str(),
             Modules::Describe(m->init).c_str());
    const s32 result = reinterpret_cast<StartRoutine>(m->init)(args, argp, nullptr);
    m->started = true;
    LOG_INFO("linker", "%s started, result %d", m->name.c_str(), result);
    return result;
}

void RunGame() {
    Modules::Module* main_module = Modules::Main();
    if (main_module == nullptr || main_module->entry == 0) {
        Runtime::Shutdown(1, "no executable with an entry point is loaded");
    }
    std::unordered_set<Modules::Module*> seen;
    std::vector<Modules::Module*> order;
    for (Modules::Module* module : Modules::All()) {
        StartOrder(module, seen, order);
    }
    for (Modules::Module* module : order) {
        if (module != main_module && !module->started) {
            StartModule(module, 0, nullptr);
        }
    }

    static EntryArguments arguments{1, 0, {"eboot.bin", nullptr, nullptr}};
    using ExitFunction = PS4_ABI void (*)();
    using EntryPoint = PS4_ABI void (*)(const EntryArguments*, ExitFunction);
    LOG_INFO("linker", "entering the game at %s", Modules::Describe(main_module->entry).c_str());
    Log::Flush();
    reinterpret_cast<EntryPoint>(main_module->entry)(&arguments, &AtExitFromEntry);
    LOG_INFO("linker", "the game's entry point returned");
}

void RestoreGameFxaa() {
    const u64 at = g_fxaa_patched.exchange(0, std::memory_order_acq_rel);
    if (at == 0) {
        return;
    }
    const u8 was[] = {0x20, 0xC1}; // and cl, al: the game's own rule again
    DWORD old = 0; // the code is read-and-run once the game is loaded: writable for the two bytes only
    if (!VirtualProtect(reinterpret_cast<void*>(at), sizeof(was), PAGE_EXECUTE_READWRITE, &old)) {
        LOG_WARN("linker", "dlss_skip_fxaa: the game's FXAA could not be put back (error %lu)", GetLastError());
        return;
    }
    std::memcpy(reinterpret_cast<void*>(at), was, sizeof(was));
    VirtualProtect(reinterpret_cast<void*>(at), sizeof(was), old, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(at), sizeof(was));
    LOG_INFO("linker", "dlss_skip_fxaa: DLSS does not run, so the game's own anti-aliasing is back (FXAA)");
}

void ReapplyGameFxaa() {
    const u64 at = g_fxaa_site.load(std::memory_order_acquire);
    if (at == 0 || g_fxaa_patched.load(std::memory_order_acquire) != 0) {
        return; // never patched (no DLSS from the start), or still patched
    }
    const u8 now[] = {0x88, 0xC1}; // mov cl, al: the pass only tone-maps again, DLSS smooths
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(at), sizeof(now), PAGE_EXECUTE_READWRITE, &old)) {
        LOG_WARN("linker", "dlss_skip_fxaa: the FXAA could not be taken out again (error %lu)", GetLastError());
        return;
    }
    std::memcpy(reinterpret_cast<void*>(at), now, sizeof(now));
    VirtualProtect(reinterpret_cast<void*>(at), sizeof(now), old, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(at), sizeof(now));
    g_fxaa_patched.store(at, std::memory_order_release);
    LOG_INFO("linker", "dlss_skip_fxaa: DLSS runs again, so the game's FXAA is out again");
}

} // namespace Linker
