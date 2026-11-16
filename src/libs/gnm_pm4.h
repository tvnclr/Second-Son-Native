// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// The command-stream vocabulary of the PS4's GPU (an AMD "Liverpool" core, programmed with PM4
// packets). The game builds its command buffers out of these packets: most of them it writes
// itself (the statically linked Gnm library), some it asks the graphics driver to write
// (src/libs/gnm.cpp). The stand-in GPU (src/libs/gnm_gpu.cpp) and, later, the real command reader
// parse the same words, so everything about the encoding lives here.
//
// A command buffer is a sequence of 32-bit words. Each packet starts with a header word whose top
// two bits give the packet type:
//
//   type 3   11cc cccc cccc cccc oooo oooo 0000 00sp
//            c = number of body words minus one (14 bits; 0x3fff means "no body": a 1-word packet)
//            o = operation code (kOp...)
//            s = 1 when the packet belongs to the compute pipeline, 0 for graphics
//            p = 1 when the packet is skipped while GPU predication says "do not draw"
//   type 0   00cc cccc cccc cccc rrrr rrrr rrrr rrrr   plain register write, c + 1 values from r
//   type 2   10.. ....                                 one-word filler
//
// Register-setting packets (kOpSet...Reg) carry the register number in the first body word,
// relative to the start of their register space, followed by one value per consecutive register.
namespace Pm4 {

// ---- header encoding ---------------------------------------------------------------------------

inline constexpr u32 kFlagPredicate = 1u << 0;
inline constexpr u32 kFlagCompute = 1u << 1;

// Header of a type-3 packet with `body_words` (1..0x4000) words after the header.
constexpr u32 Header(u32 op, u32 body_words, u32 flags = 0) {
    return 0xC0000000u | (((body_words - 1) & 0x3FFFu) << 16) | ((op & 0xFFu) << 8) | flags;
}
constexpr u32 PacketType(u32 header) { return header >> 30; }
constexpr u32 PacketOp(u32 header) { return (header >> 8) & 0xFFu; }
// Body length of a type-3 or type-0 packet. A count field of 0x3fff wraps to an empty body.
constexpr u32 BodyWords(u32 header) { return (((header >> 16) & 0x3FFFu) + 1) & 0x3FFFu; }

// ---- operation codes (type 3) ------------------------------------------------------------------

inline constexpr u32 kOpNop = 0x10;
inline constexpr u32 kOpSetBase = 0x11;
inline constexpr u32 kOpClearState = 0x12;
inline constexpr u32 kOpIndexBufferSize = 0x13;
inline constexpr u32 kOpDispatchDirect = 0x15;
inline constexpr u32 kOpDispatchIndirect = 0x16;
inline constexpr u32 kOpCondExec = 0x22;
inline constexpr u32 kOpDrawIndirect = 0x24;
inline constexpr u32 kOpDrawIndexIndirect = 0x25;
inline constexpr u32 kOpIndexBase = 0x26;
inline constexpr u32 kOpDrawIndex2 = 0x27;
inline constexpr u32 kOpContextControl = 0x28;
inline constexpr u32 kOpIndexType = 0x2A;
inline constexpr u32 kOpDrawIndirectMulti = 0x2C;
inline constexpr u32 kOpDrawIndexAuto = 0x2D;
inline constexpr u32 kOpNumInstances = 0x2F;
inline constexpr u32 kOpDrawIndexOffset2 = 0x35;
inline constexpr u32 kOpWriteData = 0x37;
inline constexpr u32 kOpDrawIndexIndirectMulti = 0x38;
inline constexpr u32 kOpMemSemaphore = 0x39;
inline constexpr u32 kOpWaitRegMem = 0x3C;
inline constexpr u32 kOpIndirectBuffer = 0x3F;
inline constexpr u32 kOpCopyData = 0x40;
inline constexpr u32 kOpEventWrite = 0x46;
inline constexpr u32 kOpEventWriteEop = 0x47;
inline constexpr u32 kOpEventWriteEos = 0x48;
inline constexpr u32 kOpReleaseMem = 0x49;
inline constexpr u32 kOpDmaData = 0x50;
inline constexpr u32 kOpAcquireMem = 0x58;
inline constexpr u32 kOpRewind = 0x59;
inline constexpr u32 kOpSetConfigReg = 0x68;
inline constexpr u32 kOpSetContextReg = 0x69;
inline constexpr u32 kOpSetShReg = 0x76;
inline constexpr u32 kOpSetQueueReg = 0x78;
inline constexpr u32 kOpSetUconfigReg = 0x79;
inline constexpr u32 kOpDrawIndexIndirectCountMulti = 0x9D; // Sony's addition to the AMD set

// ---- markers ------------------------------------------------------------------------------------
// The GPU skips kOpNop packets, so the driver and the tools use their bodies as side channels.
// The first body word says what the rest of the body means.

inline constexpr u32 kMarkPush = 0x68750001;      // start of a named group; text follows
inline constexpr u32 kMarkPop = 0x68750002;       // end of the innermost group
inline constexpr u32 kMarkSet = 0x68750003;       // a named point; text follows
inline constexpr u32 kMarkPushColor = 0x6875000E; // like kMarkPush, text then a 32-bit colour
inline constexpr u32 kMarkSetColor = 0x6875000F;  // like kMarkSet, text then a 32-bit colour
// The flip request. The game ends the last command buffer of a frame with a 64-word kOpNop that
// carries one of the kMarkFlipRequest... values; sceGnmSubmitAndFlipCommandBuffers rewrites it in
// place (see gnm.cpp, PatchFlipRequest) and leaves kMarkFlipPatched where the GPU performs the flip.
inline constexpr u32 kMarkFlipPatched = 0x68750776;
inline constexpr u32 kMarkFlipRequest = 0x68750777;
inline constexpr u32 kMarkFlipRequestLabel = 0x68750778;    // + address and value to write after
inline constexpr u32 kMarkFlipRequestEop = 0x68750780;      // + end-of-pipe interrupt after
inline constexpr u32 kMarkFlipRequestEopLabel = 0x68750781; // + both
inline constexpr u32 kFlipRequestWords = 64;
// "Update" variants of the shader setters wrap a context-register write in a kOpNop instead of
// executing it: body = { kMarkContextUpdate | register, value... }.
inline constexpr u32 kMarkContextUpdate = 0xC01E0000;

// ---- registers the driver writes ----------------------------------------------------------------
// Numbers are relative to the register space of the packet that sets them. Names follow AMD's
// public register lists for this GPU family.

// Shader registers (kOpSetShReg). Each graphics stage has a block of the same shape.
inline constexpr u32 kShPgmLoPs = 0x008; // program address >> 8; next register: address >> 40
inline constexpr u32 kShRsrc1Ps = 0x00A; // next register: RSRC2
inline constexpr u32 kShPgmLoVs = 0x048;
inline constexpr u32 kShRsrc1Vs = 0x04A;
inline constexpr u32 kShPgmLoGs = 0x088;
inline constexpr u32 kShRsrc1Gs = 0x08A;
inline constexpr u32 kShPgmLoEs = 0x0C8;
inline constexpr u32 kShRsrc1Es = 0x0CA;
inline constexpr u32 kShPgmLoHs = 0x108;
inline constexpr u32 kShRsrc1Hs = 0x10A;
inline constexpr u32 kShPgmLoLs = 0x148;
inline constexpr u32 kShRsrc1Ls = 0x14A;
inline constexpr u32 kShRsrc2Ls = 0x14B;
inline constexpr u32 kShComputeNumThreadX = 0x207; // then Y, Z
inline constexpr u32 kShComputePgmLo = 0x20C;      // then PGM_HI
inline constexpr u32 kShComputeRsrc1 = 0x212;      // then RSRC2
inline constexpr u32 kShComputeResourceLimits = 0x215;
inline constexpr u32 kShComputeStaticThreadMgmtSe0 = 0x216;
inline constexpr u32 kShComputeStaticThreadMgmtSe1 = 0x217;
// First user-data register of the stages that can receive the vertex / instance offset of an
// indirect draw (the draw packets name the register that gets each value).
inline constexpr u32 kShUserDataVs = 0x04C;
inline constexpr u32 kShUserDataEs = 0x0CC;
inline constexpr u32 kShUserDataLs = 0x14C;

// Context registers (kOpSetContextReg).
inline constexpr u32 kCtxCbShaderMask = 0x08F;
inline constexpr u32 kCtxSpiVsOutConfig = 0x1B1;
inline constexpr u32 kCtxSpiPsInputEna = 0x1B3; // then SPI_PS_INPUT_ADDR
inline constexpr u32 kCtxSpiPsInControl = 0x1B6;
inline constexpr u32 kCtxSpiBarycCntl = 0x1B8;
inline constexpr u32 kCtxSpiShaderPosFormat = 0x1C3;
inline constexpr u32 kCtxSpiShaderZFormat = 0x1C4; // then SPI_SHADER_COL_FORMAT
inline constexpr u32 kCtxDbShaderControl = 0x203;
inline constexpr u32 kCtxPaClVsOutCntl = 0x207;
inline constexpr u32 kCtxVgtHosMaxTessLevel = 0x286; // then VGT_HOS_MIN_TESS_LEVEL
inline constexpr u32 kCtxVgtGsOutPrimType = 0x29B;
inline constexpr u32 kCtxIaMultiVgtParam = 0x2AA;
inline constexpr u32 kCtxVgtLsHsConfig = 0x2D6;
inline constexpr u32 kCtxVgtTfParam = 0x2DB;
inline constexpr u32 kCtxVgtGsInstanceCnt = 0x2E4;
inline constexpr u32 kCtxVgtStrmoutConfig = 0x2E5;

// ---- field values --------------------------------------------------------------------------------

// VGT_DRAW_INITIATOR, the last word of every draw packet.
inline constexpr u32 kDrawSourceAutoIndex = 2;    // indices are generated: 0, 1, 2, ...
inline constexpr u32 kDrawUseOpaque = 1u << 6;    // vertex count comes from the stream-out buffer

// kOpWaitRegMem, first body word: bits 0..2 compare function, bit 4 set = poll memory (clear =
// poll a register).
inline constexpr u32 kWaitFuncEqual = 3;
inline constexpr u32 kWaitMemory = 1u << 4;

// kOpWriteData, first body word: bits 8..11 destination.
inline constexpr u32 kWriteDataDstShift = 8;
inline constexpr u32 kWriteDataDstMemorySync = 1;
inline constexpr u32 kWriteDataDstTcL2 = 2;
inline constexpr u32 kWriteDataDstMemoryAsync = 5;
inline constexpr u32 kWriteDataOneAddress = 1u << 16; // every data word goes to the same address

// kOpEventWriteEop third body word / kOpReleaseMem second body word: what to write and whether to
// raise an interrupt when the event reaches the end of the pipeline.
inline constexpr u32 kEopIntShift = 24;     // 2 bits (3 in kOpReleaseMem)
inline constexpr u32 kEopIntNone = 0;
inline constexpr u32 kEopIntOnly = 1;       // interrupt, nothing written
inline constexpr u32 kEopIntAfterWrite = 2; // interrupt once the write has landed
inline constexpr u32 kEopDataShift = 29;    // 3 bits
inline constexpr u32 kEopDataNone = 0;
inline constexpr u32 kEopData32 = 1;        // low data word
inline constexpr u32 kEopData64 = 2;        // both data words
inline constexpr u32 kEopDataGpuClock = 3;  // 64-bit GPU clock counter
inline constexpr u32 kEopDataPerfCounter = 4;
inline constexpr u32 kEopDataGds = 5;       // kOpReleaseMem only: copy from the GPU's data store

// kOpEventWrite first body word: bits 0..5 event type, bits 8..11 event index. The occlusion
// counter dump: type PIXEL_PIPE_STAT_DUMP with index ZPASS_DONE, the address in the next two words.
inline constexpr u32 kEventTypePixelPipeStatDump = 57;
inline constexpr u32 kEventIndexZpassDone = 1;
inline constexpr u32 kZpassCounterPairs = 8; // one per depth unit of the PS4's GPU, 16 bytes apart
inline constexpr u64 kZpassCounterValid = 1ull << 63;

// kOpEventWriteEos third body word, bits 29..31.
inline constexpr u32 kEosCommandShift = 29;
inline constexpr u32 kEosCommandGdsStore = 1;
inline constexpr u32 kEosCommandSignalFence = 2; // write the 32-bit value to the address

// ---- writing --------------------------------------------------------------------------------------

// Stores the given words at `at` and returns the position after them.
template <typename... Words>
inline u32* Put(u32* at, Words... words) {
    ((*at++ = static_cast<u32>(words)), ...);
    return at;
}

// A packet setting consecutive registers: header, first register number, one value each.
template <typename... Values>
inline u32* PutRegs(u32* at, u32 op, u32 first_reg, Values... values) {
    return Put(at, Header(op, 1 + sizeof...(Values)), first_reg, values...);
}
template <typename... Values>
inline u32* PutSh(u32* at, u32 first_reg, Values... values) {
    return PutRegs(at, kOpSetShReg, first_reg, values...);
}
template <typename... Values>
inline u32* PutContext(u32* at, u32 first_reg, Values... values) {
    return PutRegs(at, kOpSetContextReg, first_reg, values...);
}
// The same context-register write wrapped in a kOpNop (see kMarkContextUpdate). Same length.
template <typename... Values>
inline u32* PutContextUpdate(u32* at, u32 first_reg, Values... values) {
    return Put(at, Header(kOpNop, 1 + sizeof...(Values)), kMarkContextUpdate | first_reg, values...);
}

// A kOpNop that occupies 1 + body_words words. The driver ends most of its sequences with one;
// like the PS4's driver, only the header and the first body word (zero) are written, the rest of
// the reserved space keeps whatever the buffer held.
inline u32* PutPadding(u32* at, u32 body_words) {
    at[0] = Header(kOpNop, body_words);
    at[1] = 0;
    return at + 1 + body_words;
}

} // namespace Pm4
