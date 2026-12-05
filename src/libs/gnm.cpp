// SPDX-License-Identifier: GPL-3.0-or-later
#include <atomic>
#include <bit>
#include <cstring>
#include <initializer_list>

#include "base/log.h"
#include "core/addrspace.h"
#include "core/runtime.h"
#include "hle/hle.h"
#include "kernel/equeue.h"
#include "kernel/errors.h"
#include "kernel/sync_internal.h"
#include "libs/gnm_gpu.h"
#include "libs/gnm_init_state.h"
#include "libs/gnm_pm4.h"
#include "libs/videoout.h"

// libSceGnmDriver: the PS4's graphics driver as a game sees it. Two kinds of functions:
//
// 1. Packet writers. The game hands a place in one of its command buffers and a size in words;
//    the driver writes PM4 packets there (see gnm_pm4.h) and pads the rest with a no-op. The game
//    reserved exactly that many words, so every function checks the size it expects and the
//    words written are part of the contract: the command reader parses these buffers later.
// 2. Calls that reach the GPU: submitting command buffers, compute queues, interrupts.
//    Those go to the stand-in GPU (gnm_gpu.h).
//
// Packet-writing functions return 0 on success and -1 for a bad argument, as the PS4's do.
// A base PS4 is assumed everywhere (not the Pro model).
namespace Libs::Gnm {
namespace {

constexpr const char* kLog = "lib.gnm";

constexpr s32 kOk = 0;
constexpr s32 kFail = -1;
constexpr s32 kErrorSubmitInvalidArgument = static_cast<s32>(0x80D11000);
constexpr s32 kErrorFlipQueueFull = static_cast<s32>(0x80D11081);
constexpr s32 kErrorComputeInvalidPipe = static_cast<s32>(0x80D17000);
constexpr s32 kErrorComputeInvalidQueue = static_cast<s32>(0x80D17001);
constexpr s32 kErrorComputeInvalidRingSize = static_cast<s32>(0x80D17002);
constexpr s32 kErrorComputeInvalidRingBase = static_cast<s32>(0x80D17003);
constexpr s32 kErrorComputeInvalidReadPointer = static_cast<s32>(0x80D17004);
constexpr s32 kErrorCaptureNotLoaded = static_cast<s32>(0x80D15001);
constexpr s32 kErrorCaptureFailed = static_cast<s32>(0x80D1500F);
constexpr s32 kErrorFailure = static_cast<s32>(0x8EEE00FF);
constexpr s32 kVideoOutFlipQueueFull = static_cast<s32>(0x80290012);

constexpr u32 kDefaultStateWords = 0x100; // size of the "initialise default state" blocks
constexpr u32 kMaxCommandBufferBytes = 0x3FFFFC;
constexpr u32 kComputePipes = 7;
constexpr u32 kQueuesPerPipe = 8;
constexpr u32 kMaxComputeQueues = 64;
constexpr u32 kOffChipTessellationBufferSize = 0x800000;
constexpr u64 kTessellationFactorRingBase = 0xFF0000000ull;

// Shader stages as the indirect draw functions number them, and the first user-data register of
// each stage that can receive a draw's vertex and instance offsets.
constexpr u32 kStageCount = 7;
constexpr u32 kStageUserDataRegister[kStageCount] = {
    0, 0, Pm4::kShUserDataVs, 0, Pm4::kShUserDataEs, 0, Pm4::kShUserDataLs};
constexpr u32 kStageVs = 2, kStageEs = 4, kStageLs = 6;
constexpr u32 kIndexedIndirectArgumentsSize = 20; // five 32-bit words per indexed indirect draw
constexpr u32 kIndirectArgumentsSize = 16;        // four per non-indexed one

// Writes packets one after another.
class Writer {
public:
    explicit Writer(u32* at) : at_(at) {}

    void Packet(u32 op, std::initializer_list<u32> body, u32 flags = 0) {
        *at_++ = Pm4::Header(op, static_cast<u32>(body.size()), flags);
        for (const u32 word : body) {
            *at_++ = word;
        }
    }
    // A register-setting packet: the register number, then one value per consecutive register.
    void Set(u32 op, u32 reg, std::initializer_list<u32> values, u32 flags = 0) {
        *at_++ = Pm4::Header(op, static_cast<u32>(values.size()) + 1, flags);
        *at_++ = reg;
        for (const u32 value : values) {
            *at_++ = value;
        }
    }
    void SetSh(u32 reg, std::initializer_list<u32> values, u32 flags = 0) {
        Set(Pm4::kOpSetShReg, reg, values, flags);
    }
    void SetContext(u32 reg, std::initializer_list<u32> values) {
        Set(Pm4::kOpSetContextReg, reg, values);
    }
    // A context-register write wrapped in a no-op: the "update" form of the shader setters.
    void ContextUpdate(u32 reg, std::initializer_list<u32> values) {
        *at_++ = Pm4::Header(Pm4::kOpNop, static_cast<u32>(values.size()) + 1);
        *at_++ = Pm4::kMarkContextUpdate | reg;
        for (const u32 value : values) {
            *at_++ = value;
        }
    }
    // A no-op packet of 1 + body_words words, zero-filled: what fills the rest of a reservation.
    void Pad(u32 body_words) {
        *at_++ = Pm4::Header(Pm4::kOpNop, body_words);
        std::memset(at_, 0, 4ull * body_words);
        at_ += body_words;
    }
    void Raw(const u32* words, size_t count) {
        std::memcpy(at_, words, 4 * count);
        at_ += count;
    }
    u32* at() const { return at_; }

private:
    u32* at_;
};

u32 PredicateFlag(u32 flags) {
    return (flags & 1) != 0 ? Pm4::kFlagPredicate : 0;
}

u32 OffsetRegister(u32 stage, u32 offset) {
    return offset == 0 ? 0 : (offset & 0xFFFF) + kStageUserDataRegister[stage];
}

// ---------------------------------------------------------------------------------------------
// Default state
// ---------------------------------------------------------------------------------------------

// PS4 sceGnmDrawInitDefaultHardwareState350(buffer, size in words): writes the 256-word block
// that puts the graphics pipeline in its default state. Returns the words written, 0 when the
// room is too small.
PS4_ABI u32 sceGnmDrawInitDefaultHardwareState350(u32* buffer, u32 size) {
    if (buffer == nullptr || size < kDefaultStateWords) {
        return 0;
    }
    Writer w(buffer);
    w.Raw(Pm4::kClearContextState, std::size(Pm4::kClearContextState));
    w.Raw(Pm4::kDefaultHardwareState350, std::size(Pm4::kDefaultHardwareState350));
    w.Pad(kDefaultStateWords - static_cast<u32>(w.at() - buffer) - 1);
    return kDefaultStateWords;
}

// PS4 sceGnmDrawInitToDefaultContextState400(buffer, size): the context-register part only.
PS4_ABI u32 sceGnmDrawInitToDefaultContextState400(u32* buffer, u32 size) {
    if (buffer == nullptr || size != kDefaultStateWords) {
        return 0;
    }
    std::memset(buffer, 0, 4ull * kDefaultStateWords);
    std::memcpy(buffer, Pm4::kDefaultContextState400, sizeof(Pm4::kDefaultContextState400));
    return kDefaultStateWords;
}

// PS4 sceGnmDispatchInitDefaultHardwareState(buffer, size): the same for a compute command
// buffer.
PS4_ABI u32 sceGnmDispatchInitDefaultHardwareState(u32* buffer, u32 size) {
    if (buffer == nullptr || size < kDefaultStateWords) {
        return 0;
    }
    Writer w(buffer);
    w.SetSh(Pm4::kShComputeStaticThreadMgmtSe0, {0xFFFFFFFFu}, Pm4::kFlagCompute);
    w.SetSh(Pm4::kShComputeStaticThreadMgmtSe1, {0xFFFFFFFFu}, Pm4::kFlagCompute);
    w.SetSh(Pm4::kShComputeResourceLimits, {0x170u}, Pm4::kFlagCompute);
    w.Packet(Pm4::kOpAcquireMem, {0x28000000u, 0, 0, 0, 0, 10});
    w.Pad(kDefaultStateWords - static_cast<u32>(w.at() - buffer) - 1);
    return kDefaultStateWords;
}

// ---------------------------------------------------------------------------------------------
// Shaders
// ---------------------------------------------------------------------------------------------

// The driver's built-in shaders live in system memory on the PS4. Here a placeholder block per
// shader stands at an address the registers can hold (256-byte aligned, below 2^40); its first
// words say which built-in shader it is, so a translator can supply its own equivalent: vertex 0 =
// full-screen triangle from the vertex number, pixel 0 = constant zero to target 0, pixel 1 = no
// colour output. The renderer does not supply them yet.
constexpr u32 kEmbeddedMagic = 0x454E5353; // "SSNE"
enum class Embedded : u32 { Vertex0, Pixel0, Pixel1, Count };

u64 EmbeddedShaderAddress(Embedded which) {
    static std::atomic<u64> base{0};
    u64 address = base.load();
    if (address == 0) {
        static Kernel::Sync::Lock lock;
        Kernel::Sync::Guard guard(lock);
        address = base.load();
        if (address == 0) {
            address = AddrSpace::ReserveRuntime(AddrSpace::kPageSize, AddrSpace::kPageSize);
            if (address == 0 || !AddrSpace::Commit(address, AddrSpace::kPageSize,
                                                   AddrSpace::kRead | AddrSpace::kWrite)) {
                LOG_ERROR(kLog, "no memory for the built-in shader placeholders");
                return 0;
            }
            for (u32 i = 0; i < static_cast<u32>(Embedded::Count); ++i) {
                u32* block = reinterpret_cast<u32*>(address + 0x100ull * i);
                block[0] = kEmbeddedMagic;
                block[1] = i;
            }
            base.store(address);
        }
    }
    return address + 0x100ull * static_cast<u32>(which);
}

// PS4 sceGnmSetVsShader(buffer, size, registers, modifier). `registers` is the block the
// shader compiler emitted: [0] program address >> 8, [1] must be 0, [2] RSRC1, [3] RSRC2,
// [4] SPI_VS_OUT_CONFIG, [5] SPI_SHADER_POS_FORMAT, [6] PA_CL_VS_OUT_CNTL.
s32 WriteVsShader(u32* buffer, u32 size, const u32* regs, u32 modifier, bool update) {
    if (buffer == nullptr || size < 29 || regs == nullptr || (modifier & 0xFCFFFC3Fu) != 0 ||
        regs[1] != 0) {
        return kFail;
    }
    const u32 rsrc1 = modifier == 0 ? regs[2] : (regs[2] & 0xFCFFFC3Fu) | modifier;
    Writer w(buffer);
    w.SetSh(Pm4::kShPgmLoVs, {regs[0], 0});
    w.SetSh(Pm4::kShRsrc1Vs, {rsrc1, regs[3]});
    if (update) {
        w.ContextUpdate(Pm4::kCtxPaClVsOutCntl, {regs[6]});
        w.ContextUpdate(Pm4::kCtxSpiVsOutConfig, {regs[4]});
        w.ContextUpdate(Pm4::kCtxSpiShaderPosFormat, {regs[5]});
    } else {
        w.SetContext(Pm4::kCtxPaClVsOutCntl, {regs[6]});
        w.SetContext(Pm4::kCtxSpiVsOutConfig, {regs[4]});
        w.SetContext(Pm4::kCtxSpiShaderPosFormat, {regs[5]});
    }
    w.Pad(11);
    return kOk;
}

PS4_ABI s32 sceGnmSetVsShader(u32* buffer, u32 size, const u32* regs, u32 modifier) {
    return WriteVsShader(buffer, size, regs, modifier, false);
}

PS4_ABI s32 sceGnmUpdateVsShader(u32* buffer, u32 size, const u32* regs, u32 modifier) {
    return WriteVsShader(buffer, size, regs, modifier, true);
}

// PS4 sceGnmSetPsShader350(buffer, size, registers); null registers = no pixel shader.
// Block: [0] address >> 8, [1] 0, [2] RSRC1, [3] RSRC2, [4] SPI_SHADER_Z_FORMAT,
// [5] SPI_SHADER_COL_FORMAT, [6] SPI_PS_INPUT_ENA, [7] SPI_PS_INPUT_ADDR, [8] SPI_PS_IN_CONTROL,
// [9] SPI_BARYC_CNTL, [10] DB_SHADER_CONTROL, [11] CB_SHADER_MASK.
s32 WritePsShader(u32* buffer, u32 size, const u32* regs, bool update) {
    if (buffer == nullptr || size < 40) {
        return kFail;
    }
    Writer w(buffer);
    if (regs == nullptr) {
        w.SetSh(Pm4::kShPgmLoPs, {0, 0});
        if (update) {
            w.ContextUpdate(Pm4::kCtxDbShaderControl, {0});
        } else {
            w.SetContext(Pm4::kCtxDbShaderControl, {0});
        }
        w.SetContext(Pm4::kCtxCbShaderMask, {0xF});
        w.Pad(29);
        return kOk;
    }
    if (regs[1] != 0) {
        return kFail;
    }
    w.SetSh(Pm4::kShPgmLoPs, {regs[0], 0});
    w.SetSh(Pm4::kShRsrc1Ps, {regs[2], regs[3]});
    if (update) {
        w.ContextUpdate(Pm4::kCtxSpiShaderZFormat, {regs[4], regs[5]});
        w.ContextUpdate(Pm4::kCtxSpiPsInputEna, {regs[6], regs[7]});
        w.ContextUpdate(Pm4::kCtxSpiPsInControl, {regs[8]});
        w.ContextUpdate(Pm4::kCtxSpiBarycCntl, {regs[9]});
        w.ContextUpdate(Pm4::kCtxDbShaderControl, {regs[10]});
        w.ContextUpdate(Pm4::kCtxCbShaderMask, {regs[11]});
    } else {
        w.SetContext(Pm4::kCtxSpiShaderZFormat, {regs[4], regs[5]});
        w.SetContext(Pm4::kCtxSpiPsInputEna, {regs[6], regs[7]});
        w.SetContext(Pm4::kCtxSpiPsInControl, {regs[8]});
        w.SetContext(Pm4::kCtxSpiBarycCntl, {regs[9]});
        w.SetContext(Pm4::kCtxDbShaderControl, {regs[10]});
        w.SetContext(Pm4::kCtxCbShaderMask, {regs[11]});
    }
    w.Pad(11);
    return kOk;
}

PS4_ABI s32 sceGnmSetPsShader350(u32* buffer, u32 size, const u32* regs) {
    return WritePsShader(buffer, size, regs, false);
}

PS4_ABI s32 sceGnmUpdatePsShader350(u32* buffer, u32 size, const u32* regs) {
    return WritePsShader(buffer, size, regs, true);
}

// PS4 sceGnmSetEmbeddedVsShader(buffer, size, shader id, modifier): binds a built-in vertex
// shader. Only id 0 exists.
PS4_ABI s32 sceGnmSetEmbeddedVsShader(u32* buffer, u32 size, u32 id, u32 modifier) {
    if (id != 0) {
        return kErrorFailure;
    }
    if (buffer == nullptr || size < 29) {
        return kFail;
    }
    const u64 address = EmbeddedShaderAddress(Embedded::Vertex0);
    Writer w(buffer);
    w.SetSh(Pm4::kShPgmLoVs, {static_cast<u32>(address >> 8), static_cast<u32>(address >> 40)});
    w.SetSh(Pm4::kShRsrc1Vs, {0xC0000u, 4});
    w.SetContext(Pm4::kCtxPaClVsOutCntl, {0});
    w.SetContext(Pm4::kCtxSpiVsOutConfig, {0});
    w.SetContext(Pm4::kCtxSpiShaderPosFormat, {4});
    w.Pad(11);
    (void)modifier;
    return kOk;
}

// PS4 sceGnmSetEmbeddedPsShader(buffer, size, shader id, modifier): ids 0 and 1.
PS4_ABI s32 sceGnmSetEmbeddedPsShader(u32* buffer, u32 size, u32 id, u32 modifier) {
    if (id > 1) {
        return kErrorFailure;
    }
    if (buffer == nullptr || size < 40) {
        return kFail;
    }
    const u64 address = EmbeddedShaderAddress(id == 0 ? Embedded::Pixel0 : Embedded::Pixel1);
    const u32 lo = static_cast<u32>(address >> 8);
    const u32 hi = static_cast<u32>(address >> 40);
    Writer w(buffer);
    w.SetSh(Pm4::kShPgmLoPs, {lo, hi});
    if (id == 0) {
        w.SetSh(Pm4::kShRsrc1Ps, {0xC0000u, 4});
        w.SetContext(Pm4::kCtxSpiShaderZFormat, {0, 4});
        w.SetContext(Pm4::kCtxSpiPsInputEna, {2, 2});
        w.SetContext(Pm4::kCtxSpiPsInControl, {0});
        w.SetContext(Pm4::kCtxSpiBarycCntl, {0});
        w.SetContext(Pm4::kCtxDbShaderControl, {0x10});
        w.SetContext(Pm4::kCtxCbShaderMask, {0xF});
    } else {
        w.SetSh(Pm4::kShRsrc1Ps, {0x2000u, 0});
        w.SetContext(Pm4::kCtxSpiShaderZFormat, {0, 2});
        w.SetContext(Pm4::kCtxSpiPsInputEna, {2, 2});
        w.SetContext(Pm4::kCtxSpiPsInControl, {0});
        w.SetContext(Pm4::kCtxSpiBarycCntl, {0});
        w.SetContext(Pm4::kCtxDbShaderControl, {0x10});
        w.SetContext(Pm4::kCtxCbShaderMask, {3});
    }
    w.Pad(11);
    (void)modifier;
    return kOk;
}

// PS4 sceGnmSetEsShader(buffer, size, registers, modifier): export stage (before a geometry
// shader). Block: [0] address >> 8, [1] 0, [2] RSRC1, [3] RSRC2.
PS4_ABI s32 sceGnmSetEsShader(u32* buffer, u32 size, const u32* regs, u32 modifier) {
    if (buffer == nullptr || size < 20 || regs == nullptr || (modifier & 0xFCFFFC3Fu) != 0 ||
        regs[1] != 0) {
        return kFail;
    }
    const u32 rsrc1 = modifier == 0 ? regs[2] : (regs[2] & 0xFCFFFC3Fu) | modifier;
    Writer w(buffer);
    w.SetSh(Pm4::kShPgmLoEs, {regs[0], 0});
    w.SetSh(Pm4::kShRsrc1Es, {rsrc1, regs[3]});
    w.Pad(11);
    return kOk;
}

// PS4 sceGnmSetGsShader(buffer, size, registers). Block: [0] address >> 8, [1] 0, [2] RSRC1,
// [3] RSRC2, [4] VGT_STRMOUT_CONFIG, [5] VGT_GS_OUT_PRIM_TYPE, [6] VGT_GS_INSTANCE_CNT.
s32 WriteGsShader(u32* buffer, u32 size, const u32* regs, bool update) {
    if (buffer == nullptr || size < 29 || regs == nullptr || regs[1] != 0) {
        return kFail;
    }
    Writer w(buffer);
    w.SetSh(Pm4::kShPgmLoGs, {regs[0], 0});
    w.SetSh(Pm4::kShRsrc1Gs, {regs[2], regs[3]});
    if (update) {
        w.ContextUpdate(Pm4::kCtxVgtStrmoutConfig, {regs[4]});
        w.ContextUpdate(Pm4::kCtxVgtGsOutPrimType, {regs[5]});
        w.ContextUpdate(Pm4::kCtxVgtGsInstanceCnt, {regs[6]});
    } else {
        w.SetContext(Pm4::kCtxVgtStrmoutConfig, {regs[4]});
        w.SetContext(Pm4::kCtxVgtGsOutPrimType, {regs[5]});
        w.SetContext(Pm4::kCtxVgtGsInstanceCnt, {regs[6]});
    }
    w.Pad(11);
    return kOk;
}

PS4_ABI s32 sceGnmSetGsShader(u32* buffer, u32 size, const u32* regs) {
    return WriteGsShader(buffer, size, regs, false);
}

PS4_ABI s32 sceGnmUpdateGsShader(u32* buffer, u32 size, const u32* regs) {
    return WriteGsShader(buffer, size, regs, true);
}

// PS4 sceGnmSetHsShader(buffer, size, registers, VGT_LS_HS_CONFIG). Block: [0] address >> 8,
// [1] 0, [2] RSRC1, [3] RSRC2, [4] VGT_TF_PARAM, [5] VGT_HOS_MAX_TESS_LEVEL, [6] ..._MIN_...
s32 WriteHsShader(u32* buffer, u32 size, const u32* regs, u32 ls_hs_config, bool update) {
    if (buffer == nullptr || size < (update ? 29u : 30u) || regs == nullptr || regs[1] != 0) {
        return kFail;
    }
    Writer w(buffer);
    w.SetSh(Pm4::kShPgmLoHs, {regs[0], 0});
    w.SetSh(Pm4::kShRsrc1Hs, {regs[2], regs[3]});
    if (update) {
        w.ContextUpdate(Pm4::kCtxVgtHosMaxTessLevel, {regs[5], regs[6]});
        w.ContextUpdate(Pm4::kCtxVgtTfParam, {regs[4]});
        w.ContextUpdate(Pm4::kCtxVgtLsHsConfig, {ls_hs_config});
    } else {
        w.SetContext(Pm4::kCtxVgtHosMaxTessLevel, {regs[5], regs[6]});
        w.SetContext(Pm4::kCtxVgtTfParam, {regs[4]});
        w.SetContext(Pm4::kCtxVgtLsHsConfig, {ls_hs_config});
    }
    w.Pad(11);
    return kOk;
}

PS4_ABI s32 sceGnmSetHsShader(u32* buffer, u32 size, const u32* regs, u32 ls_hs_config) {
    return WriteHsShader(buffer, size, regs, ls_hs_config, false);
}

PS4_ABI s32 sceGnmUpdateHsShader(u32* buffer, u32 size, const u32* regs, u32 ls_hs_config) {
    return WriteHsShader(buffer, size, regs, ls_hs_config, true);
}

// PS4 sceGnmSetLsShader(buffer, size, registers, modifier): local stage (before tessellation).
PS4_ABI s32 sceGnmSetLsShader(u32* buffer, u32 size, const u32* regs, u32 modifier) {
    if (buffer == nullptr || size < 23 || regs == nullptr) {
        return kFail;
    }
    const u32 mask = (modifier & 0xFFFFFC3Fu) == 0 ? 0xFFFFFC3Fu : 0xFCFFFC3Fu;
    if ((modifier & mask) != 0 || regs[1] != 0) {
        return kFail;
    }
    const u32 rsrc1 = modifier == 0 ? regs[2] : (regs[2] & mask) | modifier;
    Writer w(buffer);
    w.SetSh(Pm4::kShPgmLoLs, {regs[0], 0});
    w.SetSh(Pm4::kShRsrc2Ls, {regs[3]});
    w.SetSh(Pm4::kShRsrc1Ls, {rsrc1, regs[3]});
    w.Pad(11);
    return kOk;
}

// PS4 sceGnmSetCsShaderWithModifier(buffer, size, registers, modifier). Block: [0] address >> 8,
// [1] 0, [2] RSRC1, [3] RSRC2, [4..6] threads per group in x, y, z.
PS4_ABI s32 sceGnmSetCsShaderWithModifier(u32* buffer, u32 size, const u32* regs, u32 modifier) {
    if (buffer == nullptr || size < 25 || regs == nullptr || (modifier & 0xFFFFFC3Fu) != 0 ||
        regs[1] != 0) {
        return kFail;
    }
    const u32 rsrc1 = modifier == 0 ? regs[2] : (regs[2] & 0xFFFFFC3Fu) | modifier;
    Writer w(buffer);
    w.SetSh(Pm4::kShComputePgmLo, {regs[0], 0});
    w.SetSh(Pm4::kShComputeRsrc1, {rsrc1, regs[3]});
    w.SetSh(Pm4::kShComputeNumThreadX, {regs[4], regs[5], regs[6]});
    w.Pad(11);
    return kOk;
}

// ---------------------------------------------------------------------------------------------
// Draws and dispatches
// ---------------------------------------------------------------------------------------------

// PS4 sceGnmDrawIndex(buffer, size, index count, index address, flags, type).
PS4_ABI s32 sceGnmDrawIndex(u32* buffer, u32 size, u32 index_count, u64 index_address, u32 flags,
                            u32 type) {
    if (buffer == nullptr || size != 10 || index_address == 0 || (index_address & 1) != 0 ||
        (flags & 0x1FFFFFFEu) != 0) {
        return kFail;
    }
    Writer w(buffer);
    w.Packet(Pm4::kOpDrawIndex2, {index_count, static_cast<u32>(index_address),
                                  static_cast<u32>(index_address >> 32), index_count, 0});
    w.Pad(3);
    (void)type;
    return kOk;
}

// PS4 sceGnmDrawIndexAuto(buffer, size, vertex count, flags): indices 0, 1, 2, ... are generated.
PS4_ABI s32 sceGnmDrawIndexAuto(u32* buffer, u32 size, u32 index_count, u32 flags) {
    if (buffer == nullptr || size != 7 || (flags & 0x1FFFFFFEu) != 0) {
        return kFail;
    }
    Writer w(buffer);
    w.Packet(Pm4::kOpDrawIndexAuto, {index_count, Pm4::kDrawSourceAutoIndex});
    w.Pad(3);
    return kOk;
}

// PS4 sceGnmDrawIndexOffset(buffer, size, first index, index count, flags).
PS4_ABI s32 sceGnmDrawIndexOffset(u32* buffer, u32 size, u32 index_offset, u32 index_count,
                                  u32 flags) {
    if (buffer == nullptr || size != 9) {
        return kFail;
    }
    Writer w(buffer);
    w.Packet(Pm4::kOpDrawIndexOffset2, {index_count, index_offset, index_count, 0},
             PredicateFlag(flags));
    w.Pad(3);
    return kOk;
}

// PS4 sceGnmDrawOpaqueAuto(buffer, size, flags): the vertex count comes from the last stream-out.
// The packet below is the natural encoding (a generated-index draw with the "opaque" bit); it
// has not been compared with a real driver's output.
PS4_ABI s32 sceGnmDrawOpaqueAuto(u32* buffer, u32 size, u32 flags) {
    if (buffer == nullptr || size != 7) {
        return kFail;
    }
    Writer w(buffer);
    w.Packet(Pm4::kOpDrawIndexAuto, {0, Pm4::kDrawSourceAutoIndex | Pm4::kDrawUseOpaque},
             PredicateFlag(flags));
    w.Pad(3);
    return kOk;
}

// PS4 sceGnmDrawIndirect(buffer, size, offset of the arguments, stage, vertex offset register,
// instance offset register, flags).
PS4_ABI s32 sceGnmDrawIndirect(u32* buffer, u32 size, u32 data_offset, u32 stage,
                               u32 vertex_register, u32 instance_register, u32 flags) {
    if (buffer == nullptr || size != 9 || stage >= kStageCount || vertex_register >= 16 ||
        instance_register >= 16) {
        return kFail;
    }
    Writer w(buffer);
    w.Packet(Pm4::kOpDrawIndirect,
             {data_offset, OffsetRegister(stage, vertex_register),
              OffsetRegister(stage, instance_register), Pm4::kDrawSourceAutoIndex},
             PredicateFlag(flags));
    w.Pad(3);
    return kOk;
}

PS4_ABI s32 sceGnmDrawIndexIndirect(u32* buffer, u32 size, u32 data_offset, u32 stage,
                                    u32 vertex_register, u32 instance_register, u32 flags) {
    if (buffer == nullptr || size != 9 || stage >= kStageCount || vertex_register >= 16 ||
        instance_register >= 16) {
        return kFail;
    }
    Writer w(buffer);
    w.Packet(Pm4::kOpDrawIndexIndirect,
             {data_offset, OffsetRegister(stage, vertex_register),
              OffsetRegister(stage, instance_register), 0},
             PredicateFlag(flags));
    w.Pad(3);
    return kOk;
}

// PS4 sceGnmDrawIndirectMulti(buffer, size, offset, draw count, stage, registers, flags).
PS4_ABI s32 sceGnmDrawIndirectMulti(u32* buffer, u32 size, u32 data_offset, u32 max_count,
                                    u32 stage, u32 vertex_register, u32 instance_register,
                                    u32 flags) {
    if (buffer == nullptr || size != 11 || stage >= kStageCount || vertex_register >= 16 ||
        instance_register >= 16) {
        return kFail;
    }
    Writer w(buffer);
    w.Packet(Pm4::kOpDrawIndirectMulti,
             {data_offset, OffsetRegister(stage, vertex_register),
              OffsetRegister(stage, instance_register), max_count, kIndirectArgumentsSize,
              Pm4::kDrawSourceAutoIndex},
             PredicateFlag(flags));
    w.Pad(3);
    return kOk;
}

bool StageTakesOffsets(u32 stage) {
    return stage == kStageVs || stage == kStageEs || stage == kStageLs;
}

PS4_ABI s32 sceGnmDrawIndexIndirectMulti(u32* buffer, u32 size, u32 data_offset, u32 max_count,
                                         u32 stage, u32 vertex_register, u32 instance_register,
                                         u32 flags) {
    if (buffer == nullptr || size != 11 || !StageTakesOffsets(stage) || vertex_register >= 16 ||
        instance_register >= 16) {
        return kFail;
    }
    Writer w(buffer);
    w.Packet(Pm4::kOpDrawIndexIndirectMulti,
             {data_offset, OffsetRegister(stage, vertex_register),
              OffsetRegister(stage, instance_register), max_count, kIndexedIndirectArgumentsSize,
              0},
             PredicateFlag(flags));
    w.Pad(3);
    return kOk;
}

// PS4 sceGnmDrawIndexIndirectCountMulti(buffer, size, offset, maximum count, address of the
// count, stage, registers, flags): the number of draws is read from memory by the GPU.
PS4_ABI s32 sceGnmDrawIndexIndirectCountMulti(u32* buffer, u32 size, u32 data_offset,
                                              u32 max_count, u64 count_address, u32 stage,
                                              u32 vertex_register, u32 instance_register,
                                              u32 flags) {
    if (buffer == nullptr || size != 16 || !StageTakesOffsets(stage) || vertex_register >= 16 ||
        instance_register >= 16) {
        return kFail;
    }
    Writer w(buffer);
    w.Pad(2);
    w.Packet(Pm4::kOpDrawIndexIndirectCountMulti,
             {data_offset, OffsetRegister(stage, vertex_register),
              OffsetRegister(stage, instance_register), (count_address != 0 ? 1u : 0u) << 30,
              max_count, static_cast<u32>(count_address), static_cast<u32>(count_address >> 32),
              kIndexedIndirectArgumentsSize, 0},
             PredicateFlag(flags));
    w.Pad(2);
    return kOk;
}

// Two draw forms whose packets are not known to this project yet. Refusing is visible to the
// game (it reserved the words); the log says so, once.
s32 UnknownPacketWriter(const char* name) {
    static std::atomic<u32> logged{0};
    if (logged.fetch_add(1) < 4) {
        LOG_ERROR(kLog, "%s: the packet this function writes is not known; nothing written",
                  name);
    }
    return kFail;
}

PS4_ABI s32 sceGnmDrawIndexMultiInstanced() {
    return UnknownPacketWriter("sceGnmDrawIndexMultiInstanced");
}

PS4_ABI s32 sceGnmDrawIndirectCountMulti() {
    return UnknownPacketWriter("sceGnmDrawIndirectCountMulti");
}

// PS4 sceGnmDispatchDirect(buffer, size, groups in x, y, z, flags).
PS4_ABI s32 sceGnmDispatchDirect(u32* buffer, u32 size, u32 x, u32 y, u32 z, u32 flags) {
    if (buffer == nullptr || size != 9 || static_cast<s32>(x | y | z) < 0) {
        return kFail;
    }
    Writer w(buffer);
    w.Packet(Pm4::kOpDispatchDirect, {x, y, z, (flags & 0x18) + 1},
             Pm4::kFlagCompute | PredicateFlag(flags));
    w.Pad(3);
    return kOk;
}

// PS4 sceGnmDispatchIndirect(buffer, size, offset of the arguments, flags).
PS4_ABI s32 sceGnmDispatchIndirect(u32* buffer, u32 size, u32 data_offset, u32 flags) {
    if (buffer == nullptr || size != 7) {
        return kFail;
    }
    Writer w(buffer);
    w.Packet(Pm4::kOpDispatchIndirect, {data_offset, (flags & 0x18) + 1},
             Pm4::kFlagCompute | PredicateFlag(flags));
    w.Pad(3);
    return kOk;
}

// PS4 sceGnmDispatchIndirectOnMec(buffer, size, address of the arguments, modifier): the form
// for compute queues, which takes an address instead of an offset.
PS4_ABI s32 sceGnmDispatchIndirectOnMec(u32* buffer, u32 size, u64 arguments, u32 modifier) {
    if (buffer == nullptr || size != 8 || arguments == 0 || (arguments & 3) != 0) {
        return kFail;
    }
    Writer w(buffer);
    w.Packet(Pm4::kOpDispatchIndirect,
             {static_cast<u32>(arguments), static_cast<u32>(arguments >> 32),
              (modifier & 0x18) | 1u},
             Pm4::kFlagCompute | PredicateFlag(modifier));
    w.Pad(3);
    return kOk;
}

// ---------------------------------------------------------------------------------------------
// Small state packets and markers
// ---------------------------------------------------------------------------------------------

// PS4 sceGnmSetVgtControl(buffer, size, primitive group size - 1, partial wave mode, switch mode).
PS4_ABI s32 sceGnmSetVgtControl(u32* buffer, u32 size, u32 group_size_minus_one,
                                u32 partial_vs_wave, u32 switch_on_eop) {
    if (buffer == nullptr || size != 3 || group_size_minus_one >= 0x100 ||
        (partial_vs_wave | switch_on_eop) >= 2) {
        return kFail;
    }
    Writer w(buffer);
    w.SetContext(Pm4::kCtxIaMultiVgtParam,
                 {((partial_vs_wave & 1) << 16) | (group_size_minus_one & 0xFFFF)});
    return kOk;
}

PS4_ABI s32 sceGnmResetVgtControl(u32* buffer, u32 size) {
    if (buffer == nullptr || size != 3) {
        return kFail;
    }
    Writer w(buffer);
    w.SetContext(Pm4::kCtxIaMultiVgtParam, {0xFF});
    return kOk;
}

// A marker is a no-op packet: the marker kind, the text with its terminator, padding. The
// reserved size the SDK computes for a text of `length` characters is body + 2 words.
u32 MarkerBodyWords(size_t length, u32 extra_bytes) {
    return static_cast<u32>(((length + 8 + extra_bytes) >> 2) +
                            ((length + 12 + extra_bytes) >> 3) * 2);
}

s32 WriteMarker(u32* buffer, u32 size, u32 kind, const char* text, const u32* colour) {
    if (buffer == nullptr || text == nullptr) {
        return kFail;
    }
    const size_t length = std::strlen(text);
    const u32 body = MarkerBodyWords(length, colour != nullptr ? 4 : 0);
    if (body + 2 != size) {
        return kFail;
    }
    buffer[0] = Pm4::Header(Pm4::kOpNop, body + 1);
    buffer[1] = kind;
    u8* bytes = reinterpret_cast<u8*>(buffer + 2);
    std::memset(bytes, 0, 4ull * body);
    std::memcpy(bytes, text, length);
    if (colour != nullptr) {
        std::memcpy(bytes + length + 1 + 8, colour, 4);
    }
    return kOk;
}

PS4_ABI s32 sceGnmInsertPushMarker(u32* buffer, u32 size, const char* text) {
    return WriteMarker(buffer, size, Pm4::kMarkPush, text, nullptr);
}

PS4_ABI s32 sceGnmInsertSetMarker(u32* buffer, u32 size, const char* text) {
    return WriteMarker(buffer, size, Pm4::kMarkSet, text, nullptr);
}

PS4_ABI s32 sceGnmInsertPushColorMarker(u32* buffer, u32 size, const char* text, u32 colour) {
    return WriteMarker(buffer, size, Pm4::kMarkPushColor, text, &colour);
}

PS4_ABI s32 sceGnmInsertSetColorMarker(u32* buffer, u32 size, const char* text, u32 colour) {
    return WriteMarker(buffer, size, Pm4::kMarkSetColor, text, &colour);
}

PS4_ABI s32 sceGnmInsertPopMarker(u32* buffer, u32 size) {
    if (buffer == nullptr || size != 6) {
        return kFail;
    }
    Writer w(buffer);
    w.Packet(Pm4::kOpNop, {Pm4::kMarkPop, 0, 0, 0, 0});
    return kOk;
}

PS4_ABI s32 sceGnmInsertDingDongMarker(u32* buffer, u32 size) {
    if (buffer == nullptr || size != 4) {
        return kFail;
    }
    Writer w(buffer);
    w.Packet(Pm4::kOpNop, {0, 0, 0});
    return kOk;
}

// PS4 sceGnmInsertWaitFlipDone(buffer, size, video handle, buffer index): makes the GPU wait
// until the display buffer is no longer queued for a flip.
PS4_ABI s32 sceGnmInsertWaitFlipDone(u32* buffer, u32 size, s32 video_handle, u32 buffer_index) {
    if (buffer == nullptr || size != 7) {
        return kFail;
    }
    const u64 label = VideoOut::BufferLabelAddress(video_handle, buffer_index);
    if (label == 0) {
        return kFail;
    }
    Writer w(buffer);
    w.Packet(Pm4::kOpWaitRegMem,
             {Pm4::kWaitMemory | Pm4::kWaitFuncEqual, static_cast<u32>(label) & ~3u,
              static_cast<u32>(label >> 32), 0, 0xFFFFFFFFu, 10});
    return kOk;
}

// ---------------------------------------------------------------------------------------------
// Submission
// ---------------------------------------------------------------------------------------------

std::atomic<u64> g_frames{0};

void NoteFirstSubmit(const char* function, u32 count, const u32* const* draw_buffers,
                     const u32* draw_sizes) {
    static std::atomic<bool> seen{false};
    if (seen.exchange(true)) {
        return;
    }
    for (u32 i = 0; i < count; ++i) {
        LOG_INFO(kLog, "first submit, buffer %u of %u: %u bytes at %p", i + 1, count,
                 draw_sizes[i], static_cast<const void*>(draw_buffers[i]));
    }
    Runtime::OnFirstGpuSubmit(function);
}

s32 Submit(const char* function, u32 count, const u32* const* draw_buffers, const u32* draw_sizes,
           const u32* const* constant_buffers, const u32* constant_sizes) {
    if (draw_buffers == nullptr || draw_sizes == nullptr) {
        return kErrorSubmitInvalidArgument;
    }
    for (u32 i = 0; i < count; ++i) {
        if (draw_sizes[i] == 0 || draw_sizes[i] > kMaxCommandBufferBytes ||
            (constant_sizes != nullptr && constant_sizes[i] > kMaxCommandBufferBytes)) {
            return kErrorSubmitInvalidArgument;
        }
    }
    NoteFirstSubmit(function, count, draw_buffers, draw_sizes);
    Gpu::CallStarts(false);
    for (u32 i = 0; i < count; ++i) {
        const u32* constants = constant_buffers != nullptr ? constant_buffers[i] : nullptr;
        const u32 constant_words = constant_sizes != nullptr ? constant_sizes[i] / 4 : 0;
        Gpu::SubmitGraphics(draw_buffers[i], draw_sizes[i] / 4, constants, constant_words);
    }
    Gpu::SubmitsDone();
    LOG_DEBUG(kLog, "%s: %u buffer pair(s)", function, count);
    return kOk;
}

// PS4 sceGnmSubmitCommandBuffers(count, draw buffers, their sizes in bytes, constant buffers,
// their sizes).
PS4_ABI s32 sceGnmSubmitCommandBuffers(u32 count, const u32* const* draw_buffers,
                                       const u32* draw_sizes, const u32* const* constant_buffers,
                                       const u32* constant_sizes) {
    return Submit("sceGnmSubmitCommandBuffers", count, draw_buffers, draw_sizes, constant_buffers,
                  constant_sizes);
}

PS4_ABI s32 sceGnmSubmitCommandBuffersForWorkload(u32 workload, u32 count,
                                                  const u32* const* draw_buffers,
                                                  const u32* draw_sizes,
                                                  const u32* const* constant_buffers,
                                                  const u32* constant_sizes) {
    (void)workload;
    return Submit("sceGnmSubmitCommandBuffersForWorkload", count, draw_buffers, draw_sizes,
                  constant_buffers, constant_sizes);
}

// The game ends the last draw buffer of a frame with a 64-word no-op that asks for a flip
// (gnm_pm4.h, kMarkFlipRequest...). The driver rewrites those 64 words in place:
//
//   words 0..4   WRITE_DATA: 1 into the display buffer's label ("queued for a flip")
//   words 5..    a no-op carrying kMarkFlipPatched: where the GPU hands the frame to the display
//   last words   what the request asked for after the flip point: a label write (5 words) or an
//                end-of-pipe event (6 words), or nothing
s32 PatchFlipRequest(u32* draw_buffer, u32 words, u32 video_handle, u32 buffer_index, u32 mode,
                     s64 argument) {
    if (draw_buffer == nullptr || words < Pm4::kFlipRequestWords) {
        return kErrorSubmitInvalidArgument;
    }
    u32* request = draw_buffer + (words - Pm4::kFlipRequestWords);
    if (request[0] != Pm4::Header(Pm4::kOpNop, Pm4::kFlipRequestWords - 1)) {
        LOG_ERROR(kLog, "submit-and-flip: the last 64 words are not a flip request (%#x)",
                  request[0]);
        return kErrorSubmitInvalidArgument;
    }
    u32 saved[7];
    std::memcpy(saved, request, sizeof(saved));
    const u32 kind = saved[1];

    const u64 label = VideoOut::BufferLabelAddress(static_cast<s32>(video_handle), buffer_index);
    const s32 queued = VideoOut::QueueFlip(static_cast<s32>(video_handle), buffer_index, mode,
                                           argument);
    if (queued != 0 || label == 0) {
        return queued == kVideoOutFlipQueueFull ? kErrorFlipQueueFull
                                                : (queued != 0 ? queued : kErrorSubmitInvalidArgument);
    }

    Writer w(request);
    w.Packet(Pm4::kOpWriteData,
             {Pm4::kWriteDataDstMemoryAsync << Pm4::kWriteDataDstShift,
              static_cast<u32>(label) & ~3u, static_cast<u32>(label >> 32), 1});
    u32 tail_words = 0;
    if (kind == Pm4::kMarkFlipRequestLabel) {
        tail_words = 5;
    } else if (kind == Pm4::kMarkFlipRequestEop || kind == Pm4::kMarkFlipRequestEopLabel) {
        tail_words = 6;
    } else if (kind != Pm4::kMarkFlipRequest) {
        LOG_WARN(kLog, "flip request of unknown kind %#x treated as a plain one", kind);
    }
    const u32 marker_body = Pm4::kFlipRequestWords - 5 - tail_words - 1;
    u32* marker = w.at();
    w.Pad(marker_body);
    marker[1] = Pm4::kMarkFlipPatched;

    const u32 event_control = (saved[5] & 0x3F) + 0x500u + (saved[6] & 0x3F) * 0x1000u;
    if (kind == Pm4::kMarkFlipRequestLabel) {
        w.Packet(Pm4::kOpWriteData, {Pm4::kWriteDataDstMemoryAsync << Pm4::kWriteDataDstShift,
                                     saved[2] & 0xFFFFFFFCu, saved[3], saved[4]});
    } else if (kind == Pm4::kMarkFlipRequestEopLabel) {
        w.Packet(Pm4::kOpEventWriteEop, {event_control, saved[2] & 0xFFFFFFFCu,
                                         (saved[3] & 0xFFFFu) | 0x22000000u, saved[4], 0});
    } else if (kind == Pm4::kMarkFlipRequestEop) {
        w.Packet(Pm4::kOpEventWriteEop, {event_control, 0, 0x01000000u, 0, 0});
    }
    return kOk;
}

// PS4 sceGnmSubmitAndFlipCommandBuffers(count, draw buffers, sizes, constant buffers, sizes,
// video handle, display buffer, flip mode, flip argument).
PS4_ABI s32 sceGnmSubmitAndFlipCommandBuffers(u32 count, u32* const* draw_buffers,
                                              const u32* draw_sizes,
                                              const u32* const* constant_buffers,
                                              const u32* constant_sizes, u32 video_handle,
                                              u32 buffer_index, u32 mode, s64 argument) {
    if (count == 0 || draw_buffers == nullptr || draw_sizes == nullptr) {
        return kErrorSubmitInvalidArgument;
    }
    const s32 patched = PatchFlipRequest(draw_buffers[count - 1], draw_sizes[count - 1] / 4,
                                         video_handle, buffer_index, mode, argument);
    if (patched != kOk) {
        return patched;
    }
    const s32 result = Submit("sceGnmSubmitAndFlipCommandBuffers", count,
                              const_cast<const u32* const*>(draw_buffers), draw_sizes, constant_buffers,
                              constant_sizes);
    if (result == kOk) {
        Gpu::GameFlipSubmitted(); // gpu_overlap_log: the game's frame ends
    }
    return result;
}

PS4_ABI s32 sceGnmSubmitAndFlipCommandBuffersForWorkload(u32 workload, u32 count,
                                                         u32* const* draw_buffers,
                                                         const u32* draw_sizes,
                                                         const u32* const* constant_buffers,
                                                         const u32* constant_sizes,
                                                         u32 video_handle, u32 buffer_index,
                                                         u32 mode, s64 argument) {
    (void)workload;
    return sceGnmSubmitAndFlipCommandBuffers(count, draw_buffers, draw_sizes, constant_buffers,
                                             constant_sizes, video_handle, buffer_index, mode,
                                             argument);
}

// PS4 sceGnmSubmitDone: the game says "this frame's submissions are complete". It must call it
// regularly even when it draws nothing, or the system considers it hung. With gpu_reader_thread
// it waits until the command reader caught up with the previous one (Gpu::GameSubmitDone).
PS4_ABI s32 sceGnmSubmitDone() {
    g_frames.fetch_add(1, std::memory_order_relaxed);
    Gpu::GameSubmitDone();
    return kOk;
}

PS4_ABI s32 sceGnmAreSubmitsAllowed() {
    return 1;
}

PS4_ABI s32 sceGnmRequestFlipAndSubmitDone() {
    LOG_WARN(kLog, "sceGnmRequestFlipAndSubmitDone is not implemented (no flip happens)");
    return sceGnmSubmitDone();
}

PS4_ABI s32 sceGnmRequestFlipAndSubmitDoneForWorkload() {
    return sceGnmRequestFlipAndSubmitDone();
}

// ---------------------------------------------------------------------------------------------
// Compute queues
// ---------------------------------------------------------------------------------------------

// A compute queue is a ring of command words in the game's memory. The game writes packets
// behind the previous ones and "rings the doorbell" with the new end offset; the GPU reports how
// far it has read through a word the game supplied.
struct ComputeQueue {
    bool mapped = false;
    u32 pipe = 0;
    const u32* ring = nullptr;
    u32 ring_words = 0;
    u32* read_pointer = nullptr;
    u32 next_offset = 0; // first word not yet executed
};

Kernel::Sync::Lock g_queues_lock;
ComputeQueue g_queues[kMaxComputeQueues];

// PS4 sceGnmMapComputeQueue(pipe, queue, ring address, ring size in words, address of the read
// pointer): returns the queue's number (1..64) for the doorbell calls, or an error.
PS4_ABI s32 sceGnmMapComputeQueue(u32 pipe, u32 queue, u64 ring_address, u32 ring_words,
                                  u32* read_pointer) {
    if (pipe >= kComputePipes) {
        return kErrorComputeInvalidPipe;
    }
    if (queue >= kQueuesPerPipe) {
        return kErrorComputeInvalidQueue;
    }
    if (ring_address == 0 || (ring_address & 0xFF) != 0) {
        return kErrorComputeInvalidRingBase;
    }
    if (!std::has_single_bit(ring_words)) {
        return kErrorComputeInvalidRingSize;
    }
    if (read_pointer == nullptr || (reinterpret_cast<u64>(read_pointer) & 3) != 0) {
        return kErrorComputeInvalidReadPointer;
    }
    Kernel::Sync::Guard guard(g_queues_lock);
    for (u32 i = 0; i < kMaxComputeQueues; ++i) {
        if (!g_queues[i].mapped) {
            g_queues[i] = ComputeQueue{true, pipe, reinterpret_cast<const u32*>(ring_address),
                                       ring_words, read_pointer, 0};
            *read_pointer = 0;
            LOG_INFO(kLog, "compute queue %u mapped: pipe %u queue %u, ring of %u words at %#llx",
                     i + 1, pipe, queue, ring_words, ring_address);
            return static_cast<s32>(i + 1);
        }
    }
    return kErrorComputeInvalidQueue;
}

PS4_ABI s32 sceGnmMapComputeQueueWithPriority(u32 pipe, u32 queue, u64 ring_address,
                                              u32 ring_words, u32* read_pointer, u32 priority) {
    (void)priority;
    return sceGnmMapComputeQueue(pipe, queue, ring_address, ring_words, read_pointer);
}

PS4_ABI s32 sceGnmUnmapComputeQueue(u32 number) {
    Kernel::Sync::Guard guard(g_queues_lock);
    if (number >= 1 && number <= kMaxComputeQueues) {
        g_queues[number - 1] = ComputeQueue{};
    }
    return kOk;
}

// PS4 sceGnmDingDong(queue number, new end offset in words): the words from the previous end
// up to this one are ready to run. An offset of 0 means the game wrapped to the ring's start.
PS4_ABI void sceGnmDingDong(u32 number, u32 next_offset) {
    if (number == 0 || number > kMaxComputeQueues) {
        return;
    }
    ComputeQueue queue;
    u32 first;
    {
        Kernel::Sync::Guard guard(g_queues_lock);
        ComputeQueue& live = g_queues[number - 1];
        if (!live.mapped || next_offset == live.next_offset || next_offset > live.ring_words) {
            return;
        }
        queue = live;
        first = live.next_offset;
        live.next_offset = next_offset;
    }
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true)) {
        LOG_INFO(kLog, "first compute submission: queue %u, words %u..%u", number, first,
                 next_offset);
    }
    Gpu::CallStarts(true);
    if (next_offset < first && next_offset != 0) {
        // Wrapped: the tail of the ring first, then from its start.
        Gpu::SubmitCompute(queue.pipe, queue.ring + first, queue.ring_words - first);
        first = 0;
    }
    const u32 end = next_offset != 0 ? next_offset : queue.ring_words;
    Gpu::SubmitCompute(queue.pipe, queue.ring + first, end - first);
    Gpu::SubmitsDone();
    Gpu::ReadPointerAfter(queue.read_pointer, next_offset); // everything up to here has run
}

PS4_ABI void sceGnmDingDongForWorkload(u32 number, u32 next_offset, u64 workload) {
    (void)workload;
    sceGnmDingDong(number, next_offset);
}

// ---------------------------------------------------------------------------------------------
// Interrupts as events
// ---------------------------------------------------------------------------------------------

// PS4 sceGnmAddEqEvent(event queue, interrupt, udata): the queue receives an event whenever the
// GPU raises that interrupt (0x40 = end of pipe, 0..6 = a compute pipe released memory).
PS4_ABI s32 sceGnmAddEqEvent(void* queue, u64 interrupt, void* udata) {
    if (!Kernel::Equeue::Register(queue, interrupt, Kernel::Equeue::kFilterGraphicsCore, udata)) {
        return Kernel::SceError(Kernel::kEBADF);
    }
    LOG_INFO(kLog, "sceGnmAddEqEvent(queue %p, interrupt %#llx)", queue, interrupt);
    return kOk;
}

PS4_ABI s32 sceGnmDeleteEqEvent(void* queue, u64 interrupt) {
    if (!Kernel::Equeue::Unregister(queue, interrupt, Kernel::Equeue::kFilterGraphicsCore)) {
        return Kernel::SceError(Kernel::kEBADF);
    }
    return kOk;
}

// PS4 sceGnmGetEqEventType(event): which interrupt an event came from.
PS4_ABI s32 sceGnmGetEqEventType(const Kernel::Equeue::Event* event) {
    return event != nullptr ? static_cast<s32>(event->data) : 0;
}

// ---------------------------------------------------------------------------------------------
// Queries, tools and things a base console answers with a constant
// ---------------------------------------------------------------------------------------------

PS4_ABI s32 sceGnmGetOffChipTessellationBufferSize() {
    return static_cast<s32>(kOffChipTessellationBufferSize);
}

// Where the game must map the tessellation factor ring: a fixed address of the system area.
PS4_ABI u64 sceGnmGetTheTessellationFactorRingBufferBaseAddress() {
    return kTessellationFactorRingBase;
}

PS4_ABI s32 sceGnmLogicalCuMaskToPhysicalCuMask(s64, s32 logical_mask) {
    return logical_mask;
}

// Workload tagging (performance tools): streams are numbered below 16.
PS4_ABI s32 sceGnmCreateWorkloadStream(u64 name, u32* stream) {
    if (name == 0 || stream == nullptr) {
        return 3;
    }
    *stream = 1;
    return 0;
}

PS4_ABI s32 sceGnmBeginWorkload(u32 stream, u64* workload) {
    if (workload == nullptr) {
        return 3;
    }
    *workload = stream < 16 ? 1 : 0;
    return stream < 16 ? 0 : 1;
}

PS4_ABI s32 sceGnmEndWorkload(u64 workload) {
    if (workload == 0) {
        return 2;
    }
    return ((workload >> 56) & 0xFF) > 15 ? 2 : 0;
}

PS4_ABI s32 sceGnmDriverTriggerCapture() {
    return kErrorCaptureNotLoaded;
}

PS4_ABI s32 sceRazorCaptureImmediate() {
    return kErrorCaptureFailed;
}

// Functions with nothing to do on this GPU, or whose answer on a retail console is "no" / 0.
PS4_ABI s32 ReturnsZero() {
    return 0;
}

PS4_ABI void ReturnsNothing() {}

HLE_FUNCTION("libSceGnmDriver", "sceGnmDrawInitDefaultHardwareState350",
             sceGnmDrawInitDefaultHardwareState350);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDrawInitToDefaultContextState400",
             sceGnmDrawInitToDefaultContextState400);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDispatchInitDefaultHardwareState",
             sceGnmDispatchInitDefaultHardwareState);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSetVsShader", sceGnmSetVsShader);
HLE_FUNCTION("libSceGnmDriver", "sceGnmUpdateVsShader", sceGnmUpdateVsShader);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSetPsShader350", sceGnmSetPsShader350);
HLE_FUNCTION("libSceGnmDriver", "sceGnmUpdatePsShader350", sceGnmUpdatePsShader350);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSetEmbeddedVsShader", sceGnmSetEmbeddedVsShader);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSetEmbeddedPsShader", sceGnmSetEmbeddedPsShader);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSetEsShader", sceGnmSetEsShader);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSetGsShader", sceGnmSetGsShader);
HLE_FUNCTION("libSceGnmDriver", "sceGnmUpdateGsShader", sceGnmUpdateGsShader);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSetHsShader", sceGnmSetHsShader);
HLE_FUNCTION("libSceGnmDriver", "sceGnmUpdateHsShader", sceGnmUpdateHsShader);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSetLsShader", sceGnmSetLsShader);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSetCsShaderWithModifier", sceGnmSetCsShaderWithModifier);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDrawIndex", sceGnmDrawIndex);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDrawIndexAuto", sceGnmDrawIndexAuto);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDrawIndexOffset", sceGnmDrawIndexOffset);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDrawOpaqueAuto", sceGnmDrawOpaqueAuto);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDrawIndirect", sceGnmDrawIndirect);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDrawIndexIndirect", sceGnmDrawIndexIndirect);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDrawIndirectMulti", sceGnmDrawIndirectMulti);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDrawIndexIndirectMulti", sceGnmDrawIndexIndirectMulti);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDrawIndexIndirectCountMulti",
             sceGnmDrawIndexIndirectCountMulti);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDrawIndexMultiInstanced", sceGnmDrawIndexMultiInstanced);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDrawIndirectCountMulti", sceGnmDrawIndirectCountMulti);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDispatchDirect", sceGnmDispatchDirect);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDispatchIndirect", sceGnmDispatchIndirect);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDispatchIndirectOnMec", sceGnmDispatchIndirectOnMec);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSetVgtControl", sceGnmSetVgtControl);
HLE_FUNCTION("libSceGnmDriver", "sceGnmResetVgtControl", sceGnmResetVgtControl);
HLE_FUNCTION("libSceGnmDriver", "sceGnmInsertPushMarker", sceGnmInsertPushMarker);
HLE_FUNCTION("libSceGnmDriver", "sceGnmInsertSetMarker", sceGnmInsertSetMarker);
HLE_FUNCTION("libSceGnmDriver", "sceGnmInsertPushColorMarker", sceGnmInsertPushColorMarker);
HLE_FUNCTION("libSceGnmDriver", "sceGnmInsertSetColorMarker", sceGnmInsertSetColorMarker);
HLE_FUNCTION("libSceGnmDriver", "sceGnmInsertPopMarker", sceGnmInsertPopMarker);
HLE_FUNCTION("libSceGnmDriver", "sceGnmInsertDingDongMarker", sceGnmInsertDingDongMarker);
HLE_FUNCTION("libSceGnmDriver", "sceGnmInsertWaitFlipDone", sceGnmInsertWaitFlipDone);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSubmitCommandBuffers", sceGnmSubmitCommandBuffers);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSubmitCommandBuffersForWorkload",
             sceGnmSubmitCommandBuffersForWorkload);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSubmitAndFlipCommandBuffers",
             sceGnmSubmitAndFlipCommandBuffers);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSubmitAndFlipCommandBuffersForWorkload",
             sceGnmSubmitAndFlipCommandBuffersForWorkload);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSubmitDone", sceGnmSubmitDone);
HLE_FUNCTION("libSceGnmDriver", "sceGnmAreSubmitsAllowed", sceGnmAreSubmitsAllowed);
HLE_FUNCTION("libSceGnmDriver", "sceGnmRequestFlipAndSubmitDone", sceGnmRequestFlipAndSubmitDone);
HLE_FUNCTION("libSceGnmDriver", "sceGnmRequestFlipAndSubmitDoneForWorkload",
             sceGnmRequestFlipAndSubmitDoneForWorkload);
HLE_FUNCTION("libSceGnmDriver", "sceGnmMapComputeQueue", sceGnmMapComputeQueue);
HLE_FUNCTION("libSceGnmDriver", "sceGnmMapComputeQueueWithPriority",
             sceGnmMapComputeQueueWithPriority);
HLE_FUNCTION("libSceGnmDriver", "sceGnmUnmapComputeQueue", sceGnmUnmapComputeQueue);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDingDong", sceGnmDingDong);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDingDongForWorkload", sceGnmDingDongForWorkload);
HLE_FUNCTION("libSceGnmDriver", "sceGnmAddEqEvent", sceGnmAddEqEvent);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDeleteEqEvent", sceGnmDeleteEqEvent);
HLE_FUNCTION("libSceGnmDriver", "sceGnmGetEqEventType", sceGnmGetEqEventType);
HLE_FUNCTION("libSceGnmDriver", "sceGnmGetOffChipTessellationBufferSize",
             sceGnmGetOffChipTessellationBufferSize);
HLE_FUNCTION("libSceGnmDriver", "sceGnmGetTheTessellationFactorRingBufferBaseAddress",
             sceGnmGetTheTessellationFactorRingBufferBaseAddress);
HLE_FUNCTION("libSceGnmDriver", "sceGnmLogicalCuMaskToPhysicalCuMask",
             sceGnmLogicalCuMaskToPhysicalCuMask);
HLE_FUNCTION("libSceGnmDriver", "sceGnmCreateWorkloadStream", sceGnmCreateWorkloadStream);
HLE_FUNCTION("libSceGnmDriver", "sceGnmBeginWorkload", sceGnmBeginWorkload);
HLE_FUNCTION("libSceGnmDriver", "sceGnmEndWorkload", sceGnmEndWorkload);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDriverTriggerCapture", sceGnmDriverTriggerCapture);
HLE_FUNCTION("libSceGnmDriver", "sceRazorCaptureImmediate", sceRazorCaptureImmediate);
HLE_FUNCTION("libSceGnmDriver", "sceGnmFlushGarlic", ReturnsNothing);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDebugHardwareStatus", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDestroyWorkloadStream", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDisableMipStatsReport", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDriverCaptureInProgress", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmDriverTraceInProgress", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmGetEqTimeStamp", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmGetGpuBlockStatus", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmGetGpuInfoStatus", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmGetLastWaitedAddress", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmGetNumTcaUnits", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmGetProtectionFaultTimeStamp", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmGetShaderProgramBaseAddress", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmGetShaderStatus", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmInsertThreadTraceMarker", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmIsUserPaEnabled", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmLogicalCuIndexToPhysicalCuIndex", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmRequestMipStatsReportAndReset", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSetGsRingSizes", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSetWaveLimitMultipliers", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceGnmSetupMipStatsReport", ReturnsZero);
HLE_FUNCTION("libSceGnmDriver", "sceRazorIsLoaded", ReturnsZero);

} // namespace
} // namespace Libs::Gnm
