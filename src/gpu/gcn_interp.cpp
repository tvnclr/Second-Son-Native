// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/gcn_interp.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>

#include "gpu/gcn_opcodes.h"
#include "kernel/memory.h"

// Facts this file rests on (AMD's published instruction set for this GPU family, and the PS4's
// conventions on top of it):
//
// * Instruction formats: see tools/gcndis.py, which lists them field by field.
// * Operand numbers: 0..103 scalar registers, 106/107 VCC (the compare result mask), 124 M0,
//   126/127 EXEC, 128..192 the integers 0..64, 193..208 the integers -1..-16, 240..247 the
//   floats 0.5, -0.5, 1, -1, 2, -2, 4, -4, 251 "VCC is zero", 252 "EXEC is zero", 253 SCC,
//   255 a 32-bit constant in the next word, 256..511 vector registers.
// * A vertex program starts with the user-data registers in s0..s15, the vertex number in v0 and
//   the instance number in v1..v3 (v1 and v2 are the instance number divided by the two step
//   rates, which the game leaves at 1).
// * A buffer descriptor is four words: address (44 bits), stride (bits 16..29 of the second
//   word), element count, and in the fourth word what each of x, y, z, w receives (three bits
//   each: 0 = zero, 1 = one, 4..7 = the element's first..fourth component), the number format
//   (bits 12..14) and the data format (bits 15..18).
// * s_swappc_b64 jumps to an address held in a register pair and leaves the return address
//   there: that is how a program calls its vertex-fetch subroutine.
namespace Gcn {
namespace {

constexpr u32 kStepLimit = 20000;
constexpr u32 kVcc = 106;
constexpr u32 kM0 = 124;
constexpr u32 kExec = 126;
constexpr u32 kExportPosition0 = 12;
constexpr u32 kExportParameter0 = 32; // up to 63

float F(u32 bits) { return std::bit_cast<float>(bits); }
u32 U(float value) { return std::bit_cast<u32>(value); }

// The PS4's multiply-add (v_mad_f32, v_mac_f32, v_madak_f32, v_madmk_f32): the product is rounded
// before the sum. Two statements, so that no compiler fuses them (v_fma_f32 is the fused one).
float MulAdd(float a, float b, float c) {
    const float product = a * b;
    return product + c;
}

float HalfToFloat(u16 half) {
    const u32 sign = (half >> 15) & 1;
    const u32 exponent = (half >> 10) & 0x1F;
    const u32 mantissa = half & 0x3FF;
    u32 bits;
    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign << 31;
        } else {
            // Subnormal: normalise it.
            u32 m = mantissa;
            s32 e = -1;
            do {
                ++e;
                m <<= 1;
            } while ((m & 0x400) == 0);
            bits = (sign << 31) | (static_cast<u32>(112 - e) << 23) | ((m & 0x3FF) << 13);
        }
    } else if (exponent == 31) {
        bits = (sign << 31) | 0x7F800000u | (mantissa << 13);
    } else {
        bits = (sign << 31) | ((exponent + 112) << 23) | (mantissa << 13);
    }
    return F(bits);
}

// Memory the game has mapped. The last mapping that answered is remembered: shaders read the
// same few buffers over and over.
bool Readable(u64 address, u64 size) {
    thread_local u64 cached_begin = 0, cached_end = 0;
    if (address >= cached_begin && address + size <= cached_end) {
        return true;
    }
    Kernel::Memory::Mapping mapping;
    if (!Kernel::Memory::Find(address, &mapping) || mapping.reserved_only ||
        address + size > mapping.address + mapping.size) {
        return false;
    }
    cached_begin = mapping.address;
    cached_end = mapping.address + mapping.size;
    return true;
}

struct BufferDescriptor {
    u64 base;
    u32 stride;
    u32 count;
    u32 select[4];
    u32 number_format;
    u32 data_format;
};

BufferDescriptor Describe(const u32* d) {
    BufferDescriptor b;
    b.base = d[0] | (static_cast<u64>(d[1] & 0xFFF) << 32);
    b.stride = (d[1] >> 16) & 0x3FFF;
    b.count = d[2];
    for (u32 i = 0; i < 4; ++i) {
        b.select[i] = (d[3] >> (3 * i)) & 7;
    }
    b.number_format = (d[3] >> 12) & 7;
    b.data_format = (d[3] >> 15) & 0xF;
    return b;
}

// The data formats of buffer elements: components and bits per component (formats 8 and 9 are
// the packed 10_10_10_2 ones, four components in one word).
constexpr struct {
    u8 components;
    u8 bits;
} kLayout[16] = {{0, 0}, {1, 8},  {1, 16}, {2, 8},  {1, 32}, {2, 16}, {0, 0}, {0, 0},
                 {0, 0}, {0, 0},  {4, 8},  {2, 32}, {4, 16}, {3, 32}, {4, 32}, {0, 0}};

// The bytes one element of a data format takes; 0 for a format that is not implemented.
u32 ElementBytes(u32 data_format) {
    if (data_format == 8 || data_format == 9) {
        return 4;
    }
    const auto layout = kLayout[data_format & 0xF];
    return layout.components * layout.bits / 8u;
}

// One element of a buffer as four 32-bit values (float bit patterns unless the number format is
// an integer one), from its ElementBytes bytes at `p`. False for a format that is not implemented.
bool ReadElement(const u8* p, u32 data_format, u32 number_format, u32 out[4]) {
    out[0] = out[1] = out[2] = 0;
    out[3] = (number_format == 4 || number_format == 5) ? 1 : U(1.0f);
    if (data_format == 8 || data_format == 9) {
        // The names run from the high bits down: 2_10_10_10 (9) has x in the low ten bits and w
        // in the top two; 10_10_10_2 (8) has w in the low two bits and x in the top ten.
        u32 packed;
        std::memcpy(&packed, p, 4);
        u32 raw[4];
        if (data_format == 9) {
            raw[0] = packed & 0x3FF, raw[1] = (packed >> 10) & 0x3FF, raw[2] = (packed >> 20) & 0x3FF;
            raw[3] = packed >> 30;
        } else {
            raw[3] = packed & 3, raw[2] = (packed >> 2) & 0x3FF, raw[1] = (packed >> 12) & 0x3FF;
            raw[0] = packed >> 22;
        }
        for (u32 i = 0; i < 4; ++i) {
            const u32 bits = i == 3 ? 2 : 10;
            const u32 max = (1u << bits) - 1;
            const s32 as_signed = static_cast<s32>(raw[i] << (32 - bits)) >> (32 - bits);
            switch (number_format) {
            case 0: out[i] = U(static_cast<float>(raw[i]) / static_cast<float>(max)); break;
            case 1: {
                const float v = static_cast<float>(as_signed) / static_cast<float>(max >> 1);
                out[i] = U(v < -1.0f ? -1.0f : v);
                break;
            }
            // Signed normalised without a zero: (2x + 1) / (2^bits - 1), so -1 and +1 are both exact.
            case 6: out[i] = U(static_cast<float>(2 * as_signed + 1) / static_cast<float>(max)); break;
            case 2: out[i] = U(static_cast<float>(raw[i])); break;
            case 3: out[i] = U(static_cast<float>(as_signed)); break;
            case 4: out[i] = raw[i]; break;
            case 5: out[i] = static_cast<u32>(as_signed); break;
            default: return false;
            }
        }
        return true;
    }
    const auto layout = kLayout[data_format & 0xF];
    if (layout.components == 0) {
        return false;
    }
    for (u32 i = 0; i < layout.components; ++i) {
        u32 raw = 0;
        std::memcpy(&raw, p + i * (layout.bits / 8), layout.bits / 8);
        const u32 max = layout.bits == 32 ? 0xFFFFFFFFu : (1u << layout.bits) - 1;
        const s32 as_signed = layout.bits == 32
                                  ? static_cast<s32>(raw)
                                  : static_cast<s32>(raw << (32 - layout.bits)) >> (32 - layout.bits);
        switch (number_format) {
        case 0: out[i] = U(static_cast<float>(static_cast<double>(raw) / max)); break;
        case 1: {
            const float v = static_cast<float>(static_cast<double>(as_signed) / (max >> 1));
            out[i] = U(v < -1.0f ? -1.0f : v);
            break;
        }
        // Signed normalised without a zero: (2x + 1) / (2^bits - 1).
        case 6: out[i] = U(static_cast<float>((2.0 * as_signed + 1.0) / max)); break;
        case 2: out[i] = U(static_cast<float>(raw)); break;
        case 3: out[i] = U(static_cast<float>(as_signed)); break;
        case 4: out[i] = raw; break;
        case 5: out[i] = static_cast<u32>(as_signed); break;
        case 7:
            if (layout.bits == 32) {
                out[i] = raw;
            } else if (layout.bits == 16) {
                out[i] = U(HalfToFloat(static_cast<u16>(raw)));
            } else {
                return false;
            }
            break;
        default: return false;
        }
    }
    return true;
}

struct Machine {
    u32 s[128] = {};
    u32 v[256] = {};
    bool scc = false;
    const u32* pc = nullptr;
    const u32* start = nullptr;
    float position[4] = {0, 0, 0, 1};
    bool have_position = false;
    float parameters[32][4] = {};
    u32 parameter_mask = 0; // bit n: parameter n was exported
    RunStatus fault = RunStatus::Ok;
    // A compute run (RunComputeThread): its memory, and which thread it is.
    ComputeMemory* memory = nullptr;
    bool compute = false;
    const PixelRun* pixel = nullptr;
    u32 writer = 0;
    u32 step_limit = kStepLimit;
    // A vertex run without a ComputeMemory: the words its buffer stores wrote, by address. They
    // never reach the game; the run's own later reads see them (ReadData).
    std::map<u64, u32> own_writes;
    // How each register's value depends on float rounding (followed in compute runs), and that of
    // what the instruction being run writes: Run() works it out from the instruction's sources
    // (SourceRounding), a float result raises it (SetF), and every register write takes it.
    Rounding s_rounding[128] = {};
    Rounding v_rounding[256] = {};
    Rounding result = Rounding::Exact;
    // SCC's rounding (from the instruction that last set it), and the strongest rounding of any
    // branch taken or not so far: once the path depends on rounding or on the threads' order,
    // everything after it does too.
    Rounding scc_rounding = Rounding::Exact;
    Rounding control = Rounding::Exact;
    void SetScc(bool value) {
        scc = value;
        scc_rounding = result;
    }
    // A compute thread's lane in its wave of 64 (its flat index in the group, as the GPU cuts a
    // group into waves), and the code of the first operand of the VOP2 or VOP3 instruction being
    // run (v_mbcnt tells a constant mask from one in a register).
    u32 lane = 0;
    u32 source0 = 0;
    // v_writelane_b32 / v_readlane_b32 (RunLane): a variable per (vector register, lane) pair.
    struct LaneSlot {
        u32 value;
        Rounding rounding;
    };
    std::map<u32, LaneSlot> lane_slots;

    // The constant that follows the instruction, fetched once however many operands name it.
    bool literal_read = false;
    u32 literal = 0;
    u32 Literal() {
        if (!literal_read) {
            literal = *pc++;
            literal_read = true;
        }
        return literal;
    }

    bool Active() const { return (s[kExec] & 1) != 0; }
    u64 Pair(u32 n) const { return s[n] | (static_cast<u64>(s[(n + 1) & 127]) << 32); }
    // Every write to a scalar register goes through here. EXEC has one bit per lane, and this
    // machine has one lane: only bit 0 exists. VCC is a lane mask too, but programs also keep
    // plain numbers in it, so it is stored whole; the mask operations that write it keep it to
    // one lane (SetMask).
    void SetS(u32 n, u32 value) {
        n &= 127;
        if (n == kExec) {
            value &= 1;
        } else if (n == kExec + 1) {
            value = 0;
        }
        s[n] = value;
        s_rounding[n] = result;
    }
    void SetPair(u32 n, u64 value) {
        SetS(n, static_cast<u32>(value));
        SetS(n + 1, static_cast<u32>(value >> 32));
    }
    // The result of an operation on lane masks.
    void SetMask(u32 n, u64 value) {
        if ((n & 0x7E) == kVcc) {
            value &= 1;
        }
        SetPair(n, value);
    }

    u32 Scalar(u32 n) {
        if (n <= 127) {
            return s[n];
        }
        if (n <= 192) {
            return n - 128;
        }
        if (n <= 208) {
            return static_cast<u32>(-static_cast<s32>(n - 192));
        }
        switch (n) {
        case 240: return U(0.5f);
        case 241: return U(-0.5f);
        case 242: return U(1.0f);
        case 243: return U(-1.0f);
        case 244: return U(2.0f);
        case 245: return U(-2.0f);
        case 246: return U(4.0f);
        case 247: return U(-4.0f);
        case 251: return Pair(kVcc) == 0;
        case 252: return Pair(kExec) == 0;
        case 253: return scc;
        case 255: return Literal();
        default: return 0;
        }
    }
    u64 Scalar64(u32 n) {
        if (n <= 127) {
            return Pair(n);
        }
        if (n >= 193 && n <= 208) {
            return static_cast<u64>(-static_cast<s64>(n - 192));
        }
        return Scalar(n);
    }
    u32 Operand(u32 n) { return n >= 256 ? v[n - 256] : Scalar(n); }
    void SetV(u32 n, u32 value) {
        if (Active()) {
            v[n & 255] = value;
            v_rounding[n & 255] = result;
        }
    }
    // A float result: rounding is in the value itself (unless it depends on the threads' order).
    void SetF(u32 n, float value) {
        result = result == Rounding::Ordered ? Rounding::Ordered : Rounding::Float;
        SetV(n, U(value));
    }
    // Compare results: one bit per lane, and this wave has one lane.
    void SetMask(u32 reg, bool bit) { SetPair(reg, bit && Active() ? 1 : 0); }
    bool Mask(u32 reg) const { return (s[reg & 127] & 1) != 0; }
};

// One word of a compute run's memory (ComputeMemory): the run's own write when there is one,
// else the private copy of the game's page, made on the first read of that page. `reader` is the
// writer number + 1 of the thread that reads, or 0 for a read of the dispatch itself (its group
// counts), which belongs to no thread.
RunStatus MemoryWord(ComputeMemory& memory, u64 address, u32 reader, u32* value) {
    if (address < memory.low || address + 4 > memory.high) {
        return RunStatus::BadMemory; // the card would read its last word: not followed here
    }
    if (const auto written = memory.written.find(address); written != memory.written.end()) {
        if (reader != 0 && written->second.writer != reader - 1) { // another thread's, or several's
            ++memory.cross_thread;
            memory.cross_address = address;
        }
        *value = written->second.value;
        return RunStatus::Ok;
    }
    const u64 page_address = address & ~0xFFFull;
    auto found = memory.pages.find(page_address);
    if (found == memory.pages.end()) {
        if (memory.pages.size() >= memory.most_pages) {
            return RunStatus::TooLarge;
        }
        if (!Readable(page_address, 4096)) {
            return RunStatus::BadMemory;
        }
        auto page = std::make_unique<ComputeMemory::Page>();
        std::memcpy(page->words, reinterpret_cast<const void*>(page_address), sizeof(page->words));
        found = memory.pages.emplace(page_address, std::move(page)).first;
    }
    ComputeMemory::Page& page = *found->second;
    const u32 index = static_cast<u32>(address - page_address) / 4;
    page.read[index / 64] |= 1ull << (index % 64);
    if (reader != 0) {
        u32& last = page.reader[index];
        last = last == 0 || last == reader ? reader : ComputeMemory::kManyReaders;
    }
    *value = page.words[index];
    return RunStatus::Ok;
}

bool ReadWord(Machine& m, u64 address, u32* value) {
    const RunStatus status = MemoryWord(*m.memory, address, m.compute || m.pixel != nullptr ? m.writer + 1 : 0, value);
    if (status != RunStatus::Ok) {
        m.fault = status;
        return false;
    }
    return true;
}

// The thread that read a word of the run's memory (ComputeMemory::Page::reader); 0: none.
u32 ReaderOf(const ComputeMemory& memory, u64 address) {
    const u64 page_address = address & ~0xFFFull;
    const auto found = memory.pages.find(page_address);
    return found == memory.pages.end() ? 0 : found->second->reader[(address - page_address) / 4];
}

// Every read of the game's memory a program makes (scalar loads, buffer loads) goes through here:
// a checked shader reads its own snapshot (ReadWord). False, with the fault set, when the bytes are
// not all readable.
bool ReadData(Machine& m, u64 address, void* out, u32 bytes) {
    if (m.memory == nullptr) {
        if (!Readable(address, bytes)) {
            m.fault = RunStatus::BadMemory;
            return false;
        }
        std::memcpy(out, reinterpret_cast<const void*>(address), bytes);
        for (auto at = m.own_writes.lower_bound(address & ~3ull); at != m.own_writes.end() && at->first < address + bytes;
             ++at) {
            for (u32 k = 0; k < 4; ++k) { // the bytes of the written word that fall in the read
                if (at->first + k >= address && at->first + k < address + bytes) {
                    static_cast<u8*>(out)[at->first + k - address] = static_cast<u8>(at->second >> (8 * k));
                }
            }
        }
        return true;
    }
    u8* to = static_cast<u8*>(out);
    for (u32 i = 0; i < bytes;) {
        const u64 at = address + i;
        const u32 shift = static_cast<u32>(at & 3);
        const u32 take = 4 - shift < bytes - i ? 4 - shift : bytes - i;
        u32 word = 0;
        if (!ReadWord(m, at & ~3ull, &word)) {
            return false;
        }
        std::memcpy(to + i, reinterpret_cast<const u8*>(&word) + shift, take);
        i += take;
    }
    return true;
}

// The rounding of what an instruction writes (Machine::result), from its sources, worked out
// before it runs (compute runs only):
// * anything made from an Ordered value is Ordered (the strongest state);
// * moves and selects pass on the largest rounding of the values they move;
// * anything else computed from a value that is not exact is Rounded;
// * a mask that decides the result (EXEC for every vector instruction, VCC or the pair named for
//   v_cndmask) makes an exact result Rounded, or Ordered when it is Ordered;
// * loads give exact values, unless their address is not;
// * float results are raised to Float where they are computed (Machine::SetF).
// Not followed: SCC (s_cselect, s_cmov) and branches.
Rounding SourceRounding(const Machine& m, u32 w) {
    using enum Rounding;
    const auto of = [&](u32 operand) {
        if (operand >= 256) {
            return m.v_rounding[operand - 256];
        }
        if (operand <= 127) {
            return m.s_rounding[operand];
        }
        if (operand == 251 || operand == 252) { // "VCC is zero", "EXEC is zero"
            return m.s_rounding[operand == 251 ? kVcc : kExec];
        }
        return Exact; // constants
    };
    const auto of_pair = [&](u32 operand) {
        return operand <= 126 ? std::max(of(operand), of(operand + 1)) : of(operand);
    };
    const auto computed = [](std::initializer_list<Rounding> sources) {
        Rounding r = Exact;
        for (const Rounding source : sources) {
            if (source == Ordered) {
                return Ordered;
            }
            r = source != Exact ? Rounded : r;
        }
        return r;
    };
    const auto passed = [](Rounding data, Rounding control) {
        return data == Ordered || control == Ordered ? Ordered
               : data != Exact                       ? data
               : control != Exact                    ? Rounded
                                                     : Exact;
    };
    const Rounding exec = m.s_rounding[kExec];
    const u32 top6 = w >> 26;
    if ((w >> 23) == 0b101111111) { // SOPP: no register written
        return Exact;
    }
    if ((w >> 23) == 0b101111110) { // SOPC: SCC from the two operands
        return computed({of(w & 0xFF), of((w >> 8) & 0xFF)});
    }
    if ((w >> 23) == 0b101111101) { // SOP1
        using namespace Sop1;
        const u32 op = (w >> 8) & 0xFF, a = w & 0xFF;
        switch (op) {
        case kSMovB32:
        case kSCmovB32: return passed(of(a), Exact);
        case kSMovB64:
        case kSCmovB64: return passed(of_pair(a), Exact);
        case kSGetpcB64:
        case kSSetpcB64:
        case kSSwappcB64: return Exact; // addresses of the program
        case kSNotB64:
        case kSWqmB64: return computed({of_pair(a)});
        default: return op >= kSAndSaveexecB64 && op <= kSXnorSaveexecB64 ? computed({of_pair(a), exec})
                                                                         : computed({of(a)});
        }
    }
    if ((w >> 28) == 0b1011) { // SOPK: a constant, or math and compares on the register
        const u32 op = (w >> 23) & 0x1F;
        return op == Sopk::kSMovkI32 || op == Sopk::kSCmovkI32 ? Exact : computed({of((w >> 16) & 0x7F)});
    }
    if ((w >> 30) == 0b10) { // SOP2
        using namespace Sop2;
        const u32 op = (w >> 23) & 0x7F, a = w & 0xFF, b = (w >> 8) & 0xFF;
        switch (op) {
        case kSCselectB32: return passed(std::max(of(a), of(b)), Exact);
        case kSCselectB64: return passed(std::max(of_pair(a), of_pair(b)), Exact);
        case kSLshlB64:
        case kSLshrB64: return computed({of_pair(a), of(b)});
        case kSAndB64:
        case kSOrB64:
        case kSXorB64:
        case kSAndn2B64:
        case kSOrn2B64:
        case kSNandB64:
        case kSNorB64:
        case kSXnorB64: return computed({of_pair(a), of_pair(b)});
        default: return computed({of(a), of(b)});
        }
    }
    if ((w >> 27) == 0b11000) { // SMRD: the address's registers
        const u32 base = ((w >> 9) & 0x3F) * 2;
        return computed({of(base), of(base + 1), ((w >> 8) & 1) != 0 || (w & 0xFF) == 255 ? Exact : of(w & 0xFF)});
    }
    if (top6 == 0b110100) { // VOP3
        const u32 w1 = *m.pc;
        const u32 op = (w >> 17) & 0x1FF;
        const u32 a = w1 & 0x1FF, b = (w1 >> 9) & 0x1FF, c = (w1 >> 18) & 0x1FF;
        if (op < 256) {
            return computed({of(a), of(b), exec});
        }
        if (op < 320) {
            switch (op - 256) {
            case Vop2::kVCndmaskB32: return passed(std::max(of(a), of(b)), std::max(of(c), exec));
            case Vop2::kVAddcU32:
            case Vop2::kVSubbU32:
            case Vop2::kVSubbrevU32: return computed({of(a), of(b), of(c), exec});
            default: return computed({of(a), of(b), exec});
            }
        }
        if (op >= 384) {
            const u32 op1 = op - 384;
            return op1 == Vop1::kVMovB32 || op1 == Vop1::kVReadfirstlaneB32 || op1 == Vop1::kVMovFedB32
                       ? passed(of(a), exec)
                       : computed({of(a), exec});
        }
        return computed({of(a), of(b), of(c), exec});
    }
    if (top6 == 0b111000 || top6 == 0b111010) { // MUBUF, MTBUF: the address's registers
        const u32 w1 = *m.pc;
        const u32 vaddr = w1 & 0xFF, desc = ((w1 >> 16) & 0x1F) * 4;
        const bool index_enable = ((w >> 13) & 1) != 0, offset_enable = ((w >> 12) & 1) != 0;
        return computed({index_enable ? of(256 + vaddr) : Exact,
                         offset_enable ? of(256 + ((vaddr + (index_enable ? 1 : 0)) & 255)) : Exact, of(w1 >> 24),
                         of(desc), of(desc + 1), of(desc + 2), exec});
    }
    if (top6 == 0b111110 || top6 == 0b111100 || top6 == 0b110010 || top6 == 0b110110) {
        return Exact; // exports, textures, interpolation, local data share: not in compute runs
    }
    if ((w >> 31) == 0 && (w & 0x1FF) == 249) { // VOP1, VOPC, VOP2 with an SDWA word (RunSdwa)
        const u32 word = *m.pc;
        const u32 a = (word & 0xFF) + (((word >> 23) & 1) != 0 ? 0 : 256);
        const u32 b = ((w >> 9) & 0xFF) + (((word >> 31) & 1) != 0 ? 0 : 256);
        const u32 d = 256 + ((w >> 17) & 0xFF);
        // A result written to part of the destination keeps the rest of it (DST_UNUSED 2).
        const Rounding kept = ((word >> 8) & 7) != 6 && ((word >> 11) & 3) == 2 ? of(d) : Exact;
        if ((w >> 25) == 0b0111111) {
            const u32 op = (w >> 9) & 0xFF;
            return op == Vop1::kVMovB32 ? passed(std::max(of(a), kept), exec) : computed({of(a), kept, exec});
        }
        if ((w >> 25) == 0b0111110) {
            return computed({of(a), of(b), exec});
        }
        switch ((w >> 25) & 0x3F) {
        case Vop2::kVCndmaskB32: return passed(std::max({of(a), of(b), kept}), std::max(of(kVcc), exec));
        case Vop2::kVAddcU32:
        case Vop2::kVSubbU32:
        case Vop2::kVSubbrevU32: return computed({of(a), of(b), of(kVcc), kept, exec});
        default: return computed({of(a), of(b), kept, exec});
        }
    }
    if ((w >> 25) == 0b0111111) { // VOP1
        const u32 op = (w >> 9) & 0xFF, a = w & 0x1FF;
        return op == Vop1::kVMovB32 || op == Vop1::kVReadfirstlaneB32 || op == Vop1::kVMovFedB32
                   ? passed(of(a), exec)
                   : computed({of(a), exec});
    }
    if ((w >> 25) == 0b0111110) { // VOPC
        return computed({of(w & 0x1FF), of(256 + ((w >> 9) & 0xFF)), exec});
    }
    if ((w >> 31) == 0) { // VOP2
        const u32 op = (w >> 25) & 0x3F, a = w & 0x1FF, b = 256 + ((w >> 9) & 0xFF);
        switch (op) {
        case Vop2::kVReadlaneB32: return Exact;              // RunLane gives the slot's own
        case Vop2::kVWritelaneB32: return passed(of(a), Exact); // the lane field is a constant
        case Vop2::kVCndmaskB32: return passed(std::max(of(a), of(b)), std::max(of(kVcc), exec));
        case Vop2::kVAddcU32:
        case Vop2::kVSubbU32:
        case Vop2::kVSubbrevU32: return computed({of(a), of(b), of(kVcc), exec});
        default: return computed({of(a), of(b), exec});
        }
    }
    return Exact;
}

bool CompareFloat(u32 kind, float a, float b) {
    switch (kind & 15) {
    case 0: return false;
    case 1: return a < b;
    case 2: return a == b;
    case 3: return a <= b;
    case 4: return a > b;
    case 5: return a < b || a > b;
    case 6: return a >= b;
    case 7: return !std::isnan(a) && !std::isnan(b);
    case 8: return std::isnan(a) || std::isnan(b);
    case 9: return !(a >= b);
    case 10: return !(a < b || a > b);
    case 11: return !(a > b);
    case 12: return !(a <= b);
    case 13: return !(a == b);
    case 14: return !(a < b);
    default: return true;
    }
}

template <typename T>
bool CompareInt(u32 kind, T a, T b) {
    switch (kind & 7) {
    case 0: return false;
    case 1: return a < b;
    case 2: return a == b;
    case 3: return a <= b;
    case 4: return a > b;
    case 5: return a != b;
    case 6: return a >= b;
    default: return true;
    }
}

// A compare instruction (VOPC numbering). `result_reg` is VCC for the short form.
bool RunCompare(Machine& m, u32 op, u32 a, u32 b, u32 result_reg) {
    bool bit;
    bool also_exec;
    if (op < 0x20 || (op >= 0x40 && op < 0x60)) { // f32, quiet and signalling
        bit = CompareFloat(op, F(a), F(b));
        also_exec = (op & 0x10) != 0;
    } else if (op >= 0x80 && op < 0x88) {
        bit = CompareInt<s32>(op, static_cast<s32>(a), static_cast<s32>(b));
        also_exec = false;
    } else if (op >= 0x90 && op < 0x98) {
        bit = CompareInt<s32>(op, static_cast<s32>(a), static_cast<s32>(b));
        also_exec = true;
    } else if (op >= 0xC0 && op < 0xC8) {
        bit = CompareInt<u32>(op, a, b);
        also_exec = false;
    } else if (op >= 0xD0 && op < 0xD8) {
        bit = CompareInt<u32>(op, a, b);
        also_exec = true;
    } else if (op == 0x88 || op == 0x98) {
        // Which kind of number the float is, tested against a set of kinds (as the translator does):
        // bits 0 and 1 the two not-a-numbers, 2 minus infinity, 3 negative, 4 negative tiny, 5
        // minus zero, then the positive ones mirrored: 6 zero, 7 tiny, 8 positive, 9 infinity.
        const bool negative = (a >> 31) != 0;
        const u32 exponent = (a >> 23) & 0xFF, fraction = a & 0x7FFFFF;
        const u32 kind = exponent == 255 ? (fraction == 0 ? (negative ? 2 : 9) : (a >> 22) & 1)
                         : exponent == 0 ? (fraction == 0 ? (negative ? 5 : 6) : (negative ? 4 : 7))
                                         : (negative ? 3 : 8);
        bit = ((b >> kind) & 1) != 0;
        also_exec = op == 0x98;
    } else {
        return false;
    }
    m.SetMask(result_reg, bit);
    if (also_exec) {
        m.SetPair(kExec, bit && m.Active() ? 1 : 0);
    }
    return true;
}

// Two-operand vector instructions (VOP2 numbering); also reached from the three-operand form.
bool RunVop2(Machine& m, u32 op, u32 d, u32 a, u32 b) {
    using namespace Vop2;
    const float fa = F(a), fb = F(b);
    switch (op) {
    case kVCndmaskB32: m.SetV(d, m.Mask(kVcc) ? b : a); return true;
    case kVAddF32: m.SetF(d, fa + fb); return true;
    case kVSubF32: m.SetF(d, fa - fb); return true;
    case kVSubrevF32: m.SetF(d, fb - fa); return true;
    case kVMulF32:
    case kVMulLegacyF32: m.SetF(d, fa * fb); return true;
    case kVMinF32:
    case kVMinLegacyF32: m.SetF(d, std::fmin(fa, fb)); return true;
    case kVMaxF32:
    case kVMaxLegacyF32: m.SetF(d, std::fmax(fa, fb)); return true;
    case kVMinI32: m.SetV(d, static_cast<s32>(a) < static_cast<s32>(b) ? a : b); return true;
    case kVMaxI32: m.SetV(d, static_cast<s32>(a) > static_cast<s32>(b) ? a : b); return true;
    case kVMinU32: m.SetV(d, a < b ? a : b); return true;
    case kVMaxU32: m.SetV(d, a > b ? a : b); return true;
    case kVLshrB32: m.SetV(d, a >> (b & 31)); return true;
    case kVLshrrevB32: m.SetV(d, b >> (a & 31)); return true;
    case kVAshrI32: m.SetV(d, static_cast<u32>(static_cast<s32>(a) >> (b & 31))); return true;
    case kVAshrrevI32: m.SetV(d, static_cast<u32>(static_cast<s32>(b) >> (a & 31))); return true;
    case kVLshlB32: m.SetV(d, a << (b & 31)); return true;
    case kVLshlrevB32: m.SetV(d, b << (a & 31)); return true;
    case kVAndB32: m.SetV(d, a & b); return true;
    case kVOrB32: m.SetV(d, a | b); return true;
    case kVXorB32: m.SetV(d, a ^ b); return true;
    case kVBfmB32: m.SetV(d, ((1u << (a & 31)) - 1) << (b & 31)); return true;
    case kVMacF32: m.SetF(d, MulAdd(fa, fb, F(m.v[d & 255]))); return true;
    case kVMadmkF32: m.SetF(d, MulAdd(fa, F(m.Literal()), fb)); return true;
    case kVMadakF32: m.SetF(d, MulAdd(fa, fb, F(m.Literal()))); return true;
    case kVAddI32: {
        const u64 sum = static_cast<u64>(a) + b;
        m.SetV(d, static_cast<u32>(sum));
        m.SetMask(kVcc, (sum >> 32) != 0);
        return true;
    }
    case kVSubI32:
        m.SetV(d, a - b);
        m.SetMask(kVcc, b > a);
        return true;
    case kVSubrevI32:
        m.SetV(d, b - a);
        m.SetMask(kVcc, a > b);
        return true;
    case kVAddcU32: {
        const u64 sum = static_cast<u64>(a) + b + (m.Mask(kVcc) ? 1 : 0);
        m.SetV(d, static_cast<u32>(sum));
        m.SetMask(kVcc, (sum >> 32) != 0);
        return true;
    }
    case kVMulI32I24: {
        const s32 x = static_cast<s32>(a << 8) >> 8, y = static_cast<s32>(b << 8) >> 8;
        m.SetV(d, static_cast<u32>(x * y));
        return true;
    }
    // Adds the number of lanes below this one set in the mask `a` (_lo: lanes 0..31, _hi: 32..63),
    // as the translator does (gcn_spirv.cpp, EmitVop2): a mask in a register is the one modelled
    // lane's, with none below it, so `b` comes back; a constant mask (-1: every lane) counts with
    // the thread's real lane, in compute programs.
    case kVMbcntLoU32B32:
    case kVMbcntHiU32B32: {
        const u32 code = m.source0;
        const bool constant = (code >= 128 && code <= 208) || (code >= 240 && code <= 247) || code == 255;
        if (!constant || !m.compute) {
            m.SetV(d, b);
            return true;
        }
        const u32 under = (1u << (m.lane & 31)) - 1; // the lanes below, in its half
        const u32 below = op == kVMbcntLoU32B32 ? (m.lane < 32 ? under : 0xFFFFFFFFu) : (m.lane < 32 ? 0 : under);
        m.SetV(d, static_cast<u32>(std::popcount(a & below)) + b);
        return true;
    }
    default: return false;
    }
}

// One-operand vector instructions (VOP1 numbering).
bool RunVop1(Machine& m, u32 op, u32 d, u32 a) {
    using namespace Vop1;
    const float fa = F(a);
    switch (op) {
    case kVNop: return true;
    case kVMovB32: m.SetV(d, a); return true;
    // The value of the wave's first lane, into a scalar register: one lane is modelled, its own
    // value (as the translator does).
    case kVReadfirstlaneB32: m.SetS(d & 127, a); return true;
    case kVCvtF32I32: m.SetF(d, static_cast<float>(static_cast<s32>(a))); return true;
    case kVCvtF32U32: m.SetF(d, static_cast<float>(a)); return true;
    case kVCvtU32F32:
        m.SetV(d, std::isnan(fa) || fa <= 0.0f ? 0u
                  : fa >= 4294967296.0f ? 0xFFFFFFFFu : static_cast<u32>(fa));
        return true;
    case kVCvtI32F32:
        m.SetV(d, std::isnan(fa) ? 0u
                  : fa >= 2147483648.0f ? 0x7FFFFFFFu
                  : fa <= -2147483648.0f ? 0x80000000u : static_cast<u32>(static_cast<s32>(fa)));
        return true;
    case kVFractF32: m.SetF(d, fa - std::floor(fa)); return true;
    case kVTruncF32: m.SetF(d, std::trunc(fa)); return true;
    case kVCeilF32: m.SetF(d, std::ceil(fa)); return true;
    case kVRndneF32: m.SetF(d, std::nearbyint(fa)); return true;
    case kVFloorF32: m.SetF(d, std::floor(fa)); return true;
    case kVExpF32: m.SetF(d, std::exp2(fa)); return true;
    case kVLogF32:
    case kVLogClampF32: m.SetF(d, std::log2(fa)); return true;
    case kVRcpF32:
    case kVRcpClampF32:
    case kVRcpLegacyF32:
    case kVRcpIflagF32: m.SetF(d, 1.0f / fa); return true;
    case kVRsqF32:
    case kVRsqClampF32:
    case kVRsqLegacyF32: m.SetF(d, 1.0f / std::sqrt(fa)); return true;
    case kVSqrtF32: m.SetF(d, std::sqrt(fa)); return true;
    // The angle is in turns: sin and cos of 2 pi times the operand.
    case kVSinF32: m.SetF(d, std::sin(fa * 6.28318530718f)); return true;
    case kVCosF32: m.SetF(d, std::cos(fa * 6.28318530718f)); return true;
    case kVNotB32: m.SetV(d, ~a); return true;
    default: return false;
    }
}

float Modify(float value, bool absolute, bool negate) {
    if (absolute) {
        value = std::fabs(value);
    }
    return negate ? -value : value;
}

// The three-operand form (two words): its own instructions, plus the VOP2, VOP1 and compare
// instructions with modifiers on the operands and on the result.
bool RunVop3(Machine& m, u32 w0, u32 w1) {
    using namespace Vop3;
    const u32 op = (w0 >> 17) & 0x1FF;
    const u32 d = w0 & 0xFF;
    if (op == kVMadU64U32) {
        // Two 32-bit numbers multiplied, plus a 64-bit one (a register pair, or a constant: the
        // negative ones reach the high word); the result takes two registers, and the carry out of
        // it goes to the scalar register bits 8..14 name (the VOP3b form), as the translator does.
        const u32 third = (w1 >> 18) & 0x1FF;
        u64 add;
        if (third >= 256) {
            add = m.v[third - 256] | (static_cast<u64>(m.v[(third - 255) & 255]) << 32);
        } else if (third <= 127) {
            add = m.Pair(third);
        } else {
            add = m.Operand(third) | (third >= 193 && third <= 208 ? 0xFFFFFFFF00000000ull : 0);
        }
        const u64 product = static_cast<u64>(m.Operand(w1 & 0x1FF)) * m.Operand((w1 >> 9) & 0x1FF);
        const u64 sum = product + add;
        m.SetV(d, static_cast<u32>(sum));
        m.SetV(d + 1, static_cast<u32>(sum >> 32));
        m.SetS((w0 >> 8) & 0x7F, sum < product && m.Active() ? 1 : 0);
        return true;
    }
    if (op == kVDivScaleF32) {
        // The first step of the GPU's exact division, as the translator does it: numbers in the
        // usual range are not scaled, so the first operand goes through (with its sign modifier)
        // and the flag that would ask v_div_fmas_f32 to undo a scaling is off. VOP3b: bits 8..14
        // name that flag's register, so there is no abs or clamp.
        u32 value = m.Operand(w1 & 0x1FF);
        if (((w1 >> 29) & 1) != 0) {
            value ^= 0x80000000u;
        }
        m.SetV(d, value);
        m.SetS((w0 >> 8) & 0x7F, 0);
        return true;
    }
    const u32 abs_bits = (w0 >> 8) & 7;
    const bool clamp = ((w0 >> 11) & 1) != 0;
    const u32 neg_bits = w1 >> 29;
    const u32 omod = (w1 >> 27) & 3;
    m.source0 = w1 & 0x1FF;
    const u32 a_raw = m.Operand(w1 & 0x1FF);
    const u32 b_raw = m.Operand((w1 >> 9) & 0x1FF);
    const u32 c_raw = m.Operand((w1 >> 18) & 0x1FF);
    // Modifiers are for floating-point operands; the integer instructions never set them.
    const auto modified = [&](u32 raw, u32 index) {
        const bool absolute = ((abs_bits >> index) & 1) != 0, negate = ((neg_bits >> index) & 1) != 0;
        return absolute || negate ? U(Modify(F(raw), absolute, negate)) : raw;
    };
    const u32 a = modified(a_raw, 0), b = modified(b_raw, 1), c = modified(c_raw, 2);
    const float fa = F(a), fb = F(b), fc = F(c);
    const auto float_result = [&](float value) {
        if (omod == 1) {
            value *= 2.0f;
        } else if (omod == 2) {
            value *= 4.0f;
        } else if (omod == 3) {
            value *= 0.5f;
        }
        if (clamp) {
            value = std::isnan(value) ? 0.0f : std::fmin(std::fmax(value, 0.0f), 1.0f);
        }
        m.SetF(d, value);
    };

    if (op < 256) { // compares: the result goes to the scalar register pair named by `d`
        return RunCompare(m, op, a, b, d & 127);
    }
    if (op < 320) {
        const u32 op2 = op - 256;
        switch (op2) {
        case Vop2::kVCndmaskB32: m.SetV(d, m.Mask((w1 >> 18) & 0x7F) ? b : a); return true;
        case Vop2::kVAddF32: float_result(fa + fb); return true;
        case Vop2::kVSubF32: float_result(fa - fb); return true;
        case Vop2::kVSubrevF32: float_result(fb - fa); return true;
        case Vop2::kVMulF32:
        case Vop2::kVMulLegacyF32: float_result(fa * fb); return true;
        case Vop2::kVMinF32: float_result(std::fmin(fa, fb)); return true;
        case Vop2::kVMaxF32: float_result(std::fmax(fa, fb)); return true;
        case Vop2::kVMacF32: float_result(MulAdd(fa, fb, F(m.v[d]))); return true;
        case Vop2::kVAddcU32: {
            const u32 carry_reg = (w1 >> 18) & 0x7F;
            const u64 sum = static_cast<u64>(a_raw) + b_raw + (m.Mask(carry_reg) ? 1 : 0);
            m.SetV(d, static_cast<u32>(sum));
            return true;
        }
        default: return RunVop2(m, op2, d, a, b);
        }
    }
    if (op >= 384) {
        const u32 op1 = op - 384;
        switch (op1) {
        case Vop1::kVRcpF32: float_result(1.0f / fa); return true;
        case Vop1::kVRsqF32: float_result(1.0f / std::sqrt(fa)); return true;
        case Vop1::kVSqrtF32: float_result(std::sqrt(fa)); return true;
        case Vop1::kVLogF32: float_result(std::log2(fa)); return true;
        case Vop1::kVExpF32: float_result(std::exp2(fa)); return true;
        case Vop1::kVFractF32: float_result(fa - std::floor(fa)); return true;
        case Vop1::kVFloorF32: float_result(std::floor(fa)); return true;
        case Vop1::kVMovB32: m.SetV(d, a); return true;
        default: return RunVop1(m, op1, d, a);
        }
    }
    switch (op) {
    case kVMadF32:
    case kVMadLegacyF32: float_result(MulAdd(fa, fb, fc)); return true;
    case kVFmaF32: float_result(std::fma(fa, fb, fc)); return true; // fused: one rounding
    case kVDivFmasF32: float_result(std::fma(fa, fb, fc)); return true; // its scaling is never made (kVDivScaleF32)
    case kVDivFixupF32: float_result(fc / fb); return true; // numerator / denominator, special cases too
    case kVMin3F32: float_result(std::fmin(fa, std::fmin(fb, fc))); return true;
    case kVMax3F32: float_result(std::fmax(fa, std::fmax(fb, fc))); return true;
    case kVMed3F32: float_result(std::fmax(std::fmin(fa, fb), std::fmin(std::fmax(fa, fb), fc))); return true;
    case kVSadU32: m.SetV(d, (a_raw > b_raw ? a_raw - b_raw : b_raw - a_raw) + c_raw); return true;
    case kVBfeU32: {
        const u32 offset = b_raw & 31, width = c_raw & 31;
        m.SetV(d, width == 0 ? 0 : (a_raw >> offset) & ((1u << width) - 1));
        return true;
    }
    case kVBfeI32: {
        const u32 offset = b_raw & 31, width = c_raw & 31;
        const u32 field = width == 0 ? 0 : (a_raw >> offset) & ((1u << width) - 1);
        m.SetV(d, width == 0 ? 0 : static_cast<u32>(static_cast<s32>(field << (32 - width)) >> (32 - width)));
        return true;
    }
    case kVBfiB32: m.SetV(d, (a_raw & b_raw) | (~a_raw & c_raw)); return true;
    case kVMulLoU32:
    case kVMulLoI32: m.SetV(d, a_raw * b_raw); return true;
    case kVMulHiU32: m.SetV(d, static_cast<u32>((static_cast<u64>(a_raw) * b_raw) >> 32)); return true;
    case kVMulHiI32:
        m.SetV(d, static_cast<u32>((static_cast<s64>(static_cast<s32>(a_raw)) * static_cast<s32>(b_raw)) >> 32));
        return true;
    case kVMadI32I24: {
        const s32 x = static_cast<s32>(a_raw << 8) >> 8, y = static_cast<s32>(b_raw << 8) >> 8;
        m.SetV(d, static_cast<u32>(x * y) + c_raw);
        return true;
    }
    case kVMadU32U24: m.SetV(d, (a_raw & 0xFFFFFF) * (b_raw & 0xFFFFFF) + c_raw); return true;
    default: return false;
    }
}

// A VOP1 (kind 1), VOPC (2) or VOP2 (3) instruction whose first operand is 249: the word after it
// is its SDWA word (the translator lists its fields: gcn_spirv.cpp, EmitSdwa). The sources: the
// register (S0, S1: a scalar register or constant code instead of a vector register), then the
// part SRC_SEL names (bytes 0..3, halves 4..5, 6 all), zero- or sign-extended (SEXT), then |x| and
// -x of the float (ABS, NEG). A compare writes VCC or the pair the word names (SD). The others'
// result, for float results, is scaled (OMOD) and clamped to [0, 1] (CLAMP), and its low bits go to
// the part of the destination DST_SEL names, the rest zero, the part's sign above it, or kept
// (DST_UNUSED 0, 1, 2).
bool RunSdwa(Machine& m, u32 w, u32 word, u32 kind) {
    const auto source = [&](u32 code, bool scalar, u32 shift, u32* out) {
        const u32 sel = (word >> shift) & 7;
        if (sel == 7 || (scalar && (code == 249 || code == 250 || code >= 254))) {
            return false;
        }
        u32 value = scalar ? m.Scalar(code) : m.v[code & 255];
        if (sel != 6) {
            const u32 offset = sel < 4 ? 8 * sel : 16 * (sel - 4), bits = sel < 4 ? 8 : 16;
            value = (value >> offset) & ((1u << bits) - 1);
            if (((word >> (shift + 3)) & 1) != 0) {
                value = static_cast<u32>(static_cast<s32>(value << (32 - bits)) >> (32 - bits));
            }
        }
        const bool negate = ((word >> (shift + 4)) & 1) != 0, absolute = ((word >> (shift + 5)) & 1) != 0;
        *out = absolute || negate ? U(Modify(F(value), absolute, negate)) : value;
        return true;
    };
    u32 a = 0, b = 0;
    if (!source(word & 0xFF, ((word >> 23) & 1) != 0, 16, &a) ||
        (kind != 1 && !source((w >> 9) & 0xFF, ((word >> 31) & 1) != 0, 24, &b))) {
        return false;
    }
    if (kind == 2) {
        return RunCompare(m, (w >> 17) & 0xFF, a, b, ((word >> 15) & 1) != 0 ? (word >> 8) & 0x7F : kVcc);
    }
    const u32 d = (w >> 17) & 0xFF;
    const u32 dst_sel = (word >> 8) & 7, unused = (word >> 11) & 3, omod = (word >> 14) & 3;
    const bool clamp = ((word >> 13) & 1) != 0;
    if (dst_sel == 7 || unused == 3) {
        return false;
    }
    const u32 old = m.v[d];
    bool float_result = false;
    if (kind == 1) {
        using namespace Vop1;
        const u32 op = (w >> 9) & 0xFF;
        if (op == kVReadfirstlaneB32 || op == kVNop) {
            return false;
        }
        float_result = op == kVCvtF32I32 || op == kVCvtF32U32 || op == kVFractF32 || op == kVTruncF32 ||
                       op == kVCeilF32 || op == kVRndneF32 || op == kVFloorF32 || op == kVExpF32 || op == kVLogF32 ||
                       op == kVLogClampF32 || op == kVRcpF32 || op == kVRcpClampF32 || op == kVRcpLegacyF32 ||
                       op == kVRcpIflagF32 || op == kVRsqF32 || op == kVRsqClampF32 || op == kVRsqLegacyF32 ||
                       op == kVSqrtF32 || op == kVSinF32 || op == kVCosF32;
        if (!RunVop1(m, op, d, a)) {
            return false;
        }
    } else {
        using namespace Vop2;
        const u32 op = (w >> 25) & 0x3F;
        if (op == kVReadlaneB32 || op == kVWritelaneB32 || op == kVMadmkF32 || op == kVMadakF32 || op == kVMacF32) {
            return false;
        }
        float_result = op == kVAddF32 || op == kVSubF32 || op == kVSubrevF32 || op == kVMulF32 ||
                       op == kVMulLegacyF32 || op == kVMinF32 || op == kVMaxF32 || op == kVMinLegacyF32 ||
                       op == kVMaxLegacyF32;
        m.source0 = (word & 0xFF) + (((word >> 23) & 1) != 0 ? 0 : 256);
        if (!RunVop2(m, op, d, a, b)) {
            return false;
        }
    }
    if ((omod != 0 || clamp) && !float_result) {
        return false; // an integer result's saturation (the translator refuses it too)
    }
    if (!m.Active() || (omod == 0 && !clamp && dst_sel == 6)) {
        return true;
    }
    u32 result = m.v[d];
    if (omod != 0 || clamp) {
        float f = F(result) * (omod == 1 ? 2.0f : omod == 2 ? 4.0f : omod == 3 ? 0.5f : 1.0f);
        if (clamp) {
            f = std::fmin(std::fmax(f, 0.0f), 1.0f);
        }
        result = U(f);
    }
    if (dst_sel != 6) {
        const u32 offset = dst_sel < 4 ? 8 * dst_sel : 16 * (dst_sel - 4), bits = dst_sel < 4 ? 8 : 16;
        const u32 mask = ((1u << bits) - 1) << offset;
        const u32 field = (result << offset) & mask;
        if (unused == 2) {
            result = (old & ~mask) | field;
        } else if (unused == 1 && offset + bits < 32 && ((result >> (bits - 1)) & 1) != 0) {
            result = field | (0xFFFFFFFFu << (offset + bits));
        } else {
            result = field;
        }
    }
    m.v[d] = result;
    return true;
}

bool RunSop2(Machine& m, u32 op, u32 d, u32 a_n, u32 b_n) {
    using namespace Sop2;
    switch (op) {
    case kSAndB64:
    case kSOrB64:
    case kSXorB64:
    case kSAndn2B64:
    case kSOrn2B64:
    case kSNandB64:
    case kSNorB64:
    case kSXnorB64: {
        const u64 a = m.Scalar64(a_n), b = m.Scalar64(b_n);
        const u64 r = op == kSAndB64     ? a & b
                      : op == kSOrB64    ? a | b
                      : op == kSXorB64   ? a ^ b
                      : op == kSAndn2B64 ? a & ~b
                      : op == kSOrn2B64  ? a | ~b
                      : op == kSNandB64  ? ~(a & b)
                      : op == kSNorB64   ? ~(a | b)
                                         : ~(a ^ b);
        m.SetMask(d, r);
        m.SetScc(m.Pair(d) != 0);
        return true;
    }
    case kSCselectB64: m.SetPair(d, m.scc ? m.Scalar64(a_n) : m.Scalar64(b_n)); return true;
    case kSLshlB64: {
        const u64 r = m.Scalar64(a_n) << (m.Scalar(b_n) & 63);
        m.SetPair(d, r);
        m.SetScc(m.Pair(d) != 0);
        return true;
    }
    case kSLshrB64: {
        const u64 r = m.Scalar64(a_n) >> (m.Scalar(b_n) & 63);
        m.SetPair(d, r);
        m.SetScc(m.Pair(d) != 0);
        return true;
    }
    default: break;
    }
    const u32 a = m.Scalar(a_n), b = m.Scalar(b_n);
    u32 r;
    switch (op) {
    case kSAddU32: r = a + b; m.SetScc(r < a); break;
    case kSSubU32: r = a - b; m.SetScc(b > a); break;
    case kSAddI32: r = a + b; m.SetScc(((~(a ^ b) & (a ^ r)) >> 31) != 0); break;
    case kSSubI32: r = a - b; m.SetScc((((a ^ b) & (a ^ r)) >> 31) != 0); break;
    case kSMinI32: r = static_cast<s32>(a) < static_cast<s32>(b) ? a : b; m.SetScc(r == a); break;
    case kSMinU32: r = a < b ? a : b; m.SetScc(r == a); break;
    case kSMaxI32: r = static_cast<s32>(a) > static_cast<s32>(b) ? a : b; m.SetScc(r == a); break;
    case kSMaxU32: r = a > b ? a : b; m.SetScc(r == a); break;
    case kSCselectB32: r = m.scc ? a : b; break;
    case kSAndB32: r = a & b; m.SetScc(r != 0); break;
    case kSOrB32: r = a | b; m.SetScc(r != 0); break;
    case kSXorB32: r = a ^ b; m.SetScc(r != 0); break;
    case kSAndn2B32: r = a & ~b; m.SetScc(r != 0); break;
    case kSOrn2B32: r = a | ~b; m.SetScc(r != 0); break;
    case kSLshlB32: r = a << (b & 31); m.SetScc(r != 0); break;
    case kSLshrB32: r = a >> (b & 31); m.SetScc(r != 0); break;
    case kSAshrI32: r = static_cast<u32>(static_cast<s32>(a) >> (b & 31)); m.SetScc(r != 0); break;
    case kSBfmB32: r = ((1u << (a & 31)) - 1) << (b & 31); break;
    case kSMulI32: r = a * b; break;
    case kSBfeU32: {
        const u32 offset = b & 31, width = (b >> 16) & 0x7F;
        r = width == 0 ? 0 : (a >> offset) & (width >= 32 ? 0xFFFFFFFFu : (1u << width) - 1);
        m.SetScc(r != 0);
        break;
    }
    default: return false;
    }
    m.SetS(d, r);
    return true;
}

bool RunSop1(Machine& m, u32 op, u32 d, u32 a_n) {
    using namespace Sop1;
    switch (op) {
    case kSMovB32: m.SetS(d, m.Scalar(a_n)); return true;
    case kSMovB64: m.SetPair(d, m.Scalar64(a_n)); return true;
    case kSCmovB32:
        if (m.scc) {
            m.SetS(d, m.Scalar(a_n));
        }
        return true;
    case kSNotB32: m.SetS(d, ~m.Scalar(a_n)); m.SetScc(m.s[d] != 0); return true;
    case kSNotB64: {
        const u64 r = ~m.Scalar64(a_n);
        m.SetMask(d, r);
        m.SetScc(m.Pair(d) != 0);
        return true;
    }
    case kSWqmB64: { // "whole quad mode": with one lane the mask is unchanged
        const u64 r = m.Scalar64(a_n);
        m.SetPair(d, r);
        m.SetScc(m.Pair(d) != 0);
        return true;
    }
    case kSSwappcB64: {
        const u64 target = m.Scalar64(a_n);
        m.SetPair(d, reinterpret_cast<u64>(m.pc));
        if (!Readable(target, 8)) {
            m.fault = RunStatus::BadMemory;
            return true;
        }
        m.pc = reinterpret_cast<const u32*>(target);
        return true;
    }
    case kSSetpcB64: {
        const u64 target = m.Scalar64(a_n);
        if (!Readable(target, 8)) {
            m.fault = RunStatus::BadMemory;
            return true;
        }
        m.pc = reinterpret_cast<const u32*>(target);
        return true;
    }
    case kSGetpcB64: m.SetPair(d, reinterpret_cast<u64>(m.pc)); return true;
    case kSAndSaveexecB64:
    case kSOrSaveexecB64:
    case kSXorSaveexecB64:
    case kSAndn2SaveexecB64:
    case kSOrn2SaveexecB64:
    case kSNandSaveexecB64:
    case kSNorSaveexecB64:
    case kSXnorSaveexecB64: {
        const u64 exec = m.Pair(kExec), a = m.Scalar64(a_n);
        // The copy of the old EXEC keeps the old EXEC's rounding; the new EXEC takes the
        // instruction's (from the mask and the old EXEC).
        const Rounding new_exec = m.result;
        m.result = m.s_rounding[kExec];
        m.SetPair(d, exec);
        m.result = new_exec;
        const u64 r = (op == kSAndSaveexecB64     ? a & exec
                       : op == kSOrSaveexecB64    ? a | exec
                       : op == kSXorSaveexecB64   ? a ^ exec
                       : op == kSAndn2SaveexecB64 ? a & ~exec
                       : op == kSOrn2SaveexecB64  ? a | ~exec
                       : op == kSNandSaveexecB64  ? ~(a & exec)
                       : op == kSNorSaveexecB64   ? ~(a | exec)
                                                  : ~(a ^ exec)) & 1; // one lane
        m.SetPair(kExec, r);
        m.SetScc(r != 0);
        return true;
    }
    default: return false;
    }
}

bool RunSopc(Machine& m, u32 op, u32 a_n, u32 b_n) {
    using namespace Sopc;
    const u32 a = m.Scalar(a_n), b = m.Scalar(b_n);
    const s32 sa = static_cast<s32>(a), sb = static_cast<s32>(b);
    switch (op) {
    case kSCmpEqI32:
    case kSCmpEqU32: m.SetScc(a == b); return true;
    case kSCmpLgI32:
    case kSCmpLgU32: m.SetScc(a != b); return true;
    case kSCmpGtI32: m.SetScc(sa > sb); return true;
    case kSCmpGeI32: m.SetScc(sa >= sb); return true;
    case kSCmpLtI32: m.SetScc(sa < sb); return true;
    case kSCmpLeI32: m.SetScc(sa <= sb); return true;
    case kSCmpGtU32: m.SetScc(a > b); return true;
    case kSCmpGeU32: m.SetScc(a >= b); return true;
    case kSCmpLtU32: m.SetScc(a < b); return true;
    case kSCmpLeU32: m.SetScc(a <= b); return true;
    case kSBitcmp0B32: m.SetScc(((a >> (b & 31)) & 1) == 0); return true;
    case kSBitcmp1B32: m.SetScc(((a >> (b & 31)) & 1) != 0); return true;
    default: return false;
    }
}

bool RunSopk(Machine& m, u32 op, u32 d, s32 imm) {
    using namespace Sopk;
    const u32 uimm = static_cast<u32>(imm) & 0xFFFF;
    const s32 value = static_cast<s32>(m.s[d]);
    switch (op) {
    case kSMovkI32: m.SetS(d, static_cast<u32>(imm)); return true;
    case kSCmovkI32:
        if (m.scc) {
            m.SetS(d, static_cast<u32>(imm));
        }
        return true;
    case kSCmpkEqI32: m.SetScc(value == imm); return true;
    case kSCmpkLgI32: m.SetScc(value != imm); return true;
    case kSCmpkGtI32: m.SetScc(value > imm); return true;
    case kSCmpkGeI32: m.SetScc(value >= imm); return true;
    case kSCmpkLtI32: m.SetScc(value < imm); return true;
    case kSCmpkLeI32: m.SetScc(value <= imm); return true;
    case kSCmpkEqU32: m.SetScc(m.s[d] == uimm); return true;
    case kSCmpkLgU32: m.SetScc(m.s[d] != uimm); return true;
    case kSCmpkGtU32: m.SetScc(m.s[d] > uimm); return true;
    case kSCmpkGeU32: m.SetScc(m.s[d] >= uimm); return true;
    case kSCmpkLtU32: m.SetScc(m.s[d] < uimm); return true;
    case kSCmpkLeU32: m.SetScc(m.s[d] <= uimm); return true;
    case kSAddkI32: m.SetS(d, static_cast<u32>(value + imm)); return true;
    case kSMulkI32: m.SetS(d, static_cast<u32>(value * imm)); return true;
    default: return false;
    }
}

// Scalar memory reads: N words from a plain address or from a buffer descriptor's memory.
bool RunSmrd(Machine& m, u32 w) {
    using namespace Smrd;
    const u32 op = (w >> 22) & 0x1F, d = (w >> 15) & 0x7F, base_reg = ((w >> 9) & 0x3F) * 2;
    const bool immediate = ((w >> 8) & 1) != 0;
    const u32 offset = w & 0xFF;
    u32 count;
    bool through_descriptor;
    switch (op) {
    case kSLoadDword: count = 1; through_descriptor = false; break;
    case kSLoadDwordx2: count = 2; through_descriptor = false; break;
    case kSLoadDwordx4: count = 4; through_descriptor = false; break;
    case kSLoadDwordx8: count = 8; through_descriptor = false; break;
    case kSLoadDwordx16: count = 16; through_descriptor = false; break;
    case kSBufferLoadDword: count = 1; through_descriptor = true; break;
    case kSBufferLoadDwordx2: count = 2; through_descriptor = true; break;
    case kSBufferLoadDwordx4: count = 4; through_descriptor = true; break;
    case kSBufferLoadDwordx8: count = 8; through_descriptor = true; break;
    case kSBufferLoadDwordx16: count = 16; through_descriptor = true; break;
    default: return false;
    }
    u64 address = through_descriptor ? Describe(&m.s[base_reg]).base
                                     : m.Pair(base_reg) & 0xFFFFFFFFFFFCull;
    // Without an immediate offset, offset 255 names the 32-bit literal after the instruction: the
    // offset in words (not a scalar register).
    address += immediate ? 4ull * offset : offset == 255 ? 4ull * m.Literal() : (m.s[offset & 127] & ~3u);
    u32 values[16];
    if (!ReadData(m, address, values, 4 * count)) {
        return true;
    }
    for (u32 i = 0; i < count; ++i) {
        m.SetS(d + i, values[i]);
    }
    return true;
}

// Where a buffer instruction (MUBUF, MTBUF) reaches, and whether the GPU lets it: it checks every
// access against the descriptor's third word, the number of elements when the buffer has
// elements (a stride), else its size in bytes. Beyond it a read gives zero and a write does
// nothing.
struct BufferAccess {
    BufferDescriptor desc;
    u64 address;
    bool in_range;
};

BufferAccess Access(Machine& m, u32 w0, u32 w1) {
    const u32 vaddr = w1 & 0xFF, desc_reg = ((w1 >> 16) & 0x1F) * 4;
    const bool index_enable = ((w0 >> 13) & 1) != 0, offset_enable = ((w0 >> 12) & 1) != 0;
    BufferAccess access;
    access.desc = Describe(&m.s[desc_reg]);
    const u32 index = index_enable ? m.v[vaddr] : 0;
    const u32 vector_offset = offset_enable ? m.v[(vaddr + (index_enable ? 1 : 0)) & 255] : 0;
    access.address = access.desc.base + m.Scalar(w1 >> 24) + (w0 & 0xFFF) + vector_offset +
                     static_cast<u64>(access.desc.stride) * index;
    const u32 count = m.s[(desc_reg + 2) & 127];
    const u32 inside = m.Scalar(w1 >> 24) + (w0 & 0xFFF) + vector_offset;
    access.in_range = access.desc.stride == 0 ? inside < count : index < count;
    return access;
}

// Vector memory reads through a buffer descriptor (MUBUF and MTBUF formats).
bool RunBufferLoad(Machine& m, u32 w0, u32 w1, bool typed) {
    const u32 op = typed ? (w0 >> 16) & 7 : (w0 >> 18) & 0x7F;
    const u32 vdata = (w1 >> 8) & 0xFF;
    const BufferAccess access = Access(m, w0, w1);
    const BufferDescriptor& desc = access.desc;
    const u64 address = access.address;
    const bool in_range = access.in_range;

    u32 formatted = 0; // components of a formatted load, 0 = a raw one
    u32 raw_words = 0;
    if (typed) {
        if (op > Mtbuf::kTbufferLoadFormatXyzw) {
            return false;
        }
        formatted = op + 1;
    } else if (op <= Mubuf::kBufferLoadFormatXyzw) {
        formatted = op + 1;
    } else if (op == Mubuf::kBufferLoadDword) {
        raw_words = 1;
    } else if (op == Mubuf::kBufferLoadDwordx2) {
        raw_words = 2;
    } else if (op == Mubuf::kBufferLoadDwordx3) { // numbered after the four-word form
        raw_words = 3;
    } else if (op == Mubuf::kBufferLoadDwordx4) {
        raw_words = 4;
    } else if (op == Mubuf::kBufferLoadUbyte || op == Mubuf::kBufferLoadSbyte ||
               op == Mubuf::kBufferLoadUshort || op == Mubuf::kBufferLoadSshort) {
        const u32 bytes = (op == Mubuf::kBufferLoadUbyte || op == Mubuf::kBufferLoadSbyte) ? 1 : 2;
        if (!m.Active()) {
            return true; // a lane that is off reads nothing
        }
        if (!in_range) {
            m.SetV(vdata, 0);
            return true;
        }
        u32 value = 0;
        if (!ReadData(m, address, &value, bytes)) {
            return true;
        }
        if (op == Mubuf::kBufferLoadSbyte) {
            value = static_cast<u32>(static_cast<s32>(static_cast<s8>(value)));
        } else if (op == Mubuf::kBufferLoadSshort) {
            value = static_cast<u32>(static_cast<s32>(static_cast<s16>(value)));
        }
        m.SetV(vdata, value);
        return true;
    } else {
        return false;
    }
    const u32 data_format = typed ? (w0 >> 19) & 0xF : desc.data_format;
    const u32 number_format = typed ? (w0 >> 23) & 7 : desc.number_format;
    const u32 size = ElementBytes(data_format); // only the element's bytes count as read
    if (formatted != 0 && size == 0) {
        return false;
    }
    if (!m.Active()) {
        return true; // a lane that is off reads nothing
    }

    if (!in_range) {
        for (u32 i = 0; i < (raw_words != 0 ? raw_words : formatted); ++i) {
            m.SetV(vdata + i, 0);
        }
        return true;
    }
    if (raw_words != 0) {
        // Whole words: the GPU ignores the address's two low bits (dword reads are aligned).
        const u64 aligned = address & ~3ull;
        u32 values[4];
        if (!ReadData(m, aligned, values, 4 * raw_words)) {
            return true;
        }
        for (u32 i = 0; i < raw_words; ++i) {
            m.SetV(vdata + i, values[i]);
        }
        return true;
    }
    u8 bytes[16] = {};
    if (!ReadData(m, address, bytes, size)) {
        return true;
    }
    u32 element[4];
    if (!ReadElement(bytes, data_format, number_format, element)) {
        return false;
    }
    // Numbers turned into floats (normalized, scaled, 16-bit floats) are float results.
    if (number_format <= 3 || number_format == 6 || (number_format == 7 && kLayout[data_format].bits == 16)) {
        m.result = std::max(m.result, Rounding::Float);
    }
    const bool integer = number_format == 4 || number_format == 5;
    for (u32 i = 0; i < formatted; ++i) {
        const u32 select = desc.select[i];
        const u32 value = select >= 4   ? element[select - 4]
                          : select == 1 ? (integer ? 1u : U(1.0f))
                                        : 0u;
        m.SetV(vdata + i, value);
    }
    return true;
}

// The words a whole-word buffer store writes (MUBUF numbering); 0 for any other instruction.
u32 StoreWords(u32 op) {
    switch (op) {
    case Mubuf::kBufferStoreDword: return 1;
    case Mubuf::kBufferStoreDwordx2: return 2;
    case Mubuf::kBufferStoreDwordx3: return 3; // numbered after the four-word form
    case Mubuf::kBufferStoreDwordx4: return 4;
    default: return 0;
    }
}

// Whole-word buffer stores (buffer_store_dword to dwordx4), in a compute or pixel run: they go to the
// overlay (ComputeMemory::written), never to the game. The rules are the translator's
// (gcn_spirv.cpp, EmitBufferStore): the address of a load, its two low bits ignored; a lane that
// is off or outside the descriptor's range writes nothing. `offset` is the store's place in the
// program, in bytes.
bool RunBufferStore(Machine& m, u32 w0, u32 w1, u32 words, u32 offset) {
    const BufferAccess access = Access(m, w0, w1);
    if (m.memory == nullptr) {
        // A vertex run without a ComputeMemory (the vertex program 63DC0A0C writes a number per
        // vertex): the words go to the run's own overlay, as the translator's vertex stores go to
        // the card's copy (gcn_spirv.cpp, EmitBufferStore). Only the whole words of the stores.
        if (m.compute || m.pixel != nullptr) {
            return false;
        }
        if (m.Active() && access.in_range) {
            const u32 vdata = (w1 >> 8) & 0xFF;
            for (u32 i = 0; i < words; ++i) {
                m.own_writes.insert_or_assign((access.address & ~3ull) + 4ull * i, m.v[(vdata + i) & 255]);
            }
        }
        return true;
    }
    if (!m.Active()) {
        return true;
    }
    if (!access.in_range) {
        if (m.result == Rounding::Ordered) {
            m.memory->cut_by_order.insert(offset);
        }
        return true;
    }
    ComputeMemory& memory = *m.memory;
    const u32 vdata = (w1 >> 8) & 0xFF;
    const u64 aligned = access.address & ~3ull;
    for (u32 i = 0; i < words; ++i) {
        const u64 address = aligned + 4ull * i;
        if (address < memory.low || address + 4 > memory.high) {
            m.fault = RunStatus::BadMemory;
            return true;
        }
        const u32 value = m.v[(vdata + i) & 255];
        // The value's own rounding, and that of its address and of the lane being on (m.result).
        ComputeMemory::Word word{value, m.writer, offset, std::max(m.v_rounding[(vdata + i) & 255], m.result)};
        word.part = static_cast<u8>(i);
        word.value_rounding = m.v_rounding[(vdata + i) & 255];
        word.decided_by_order = m.s_rounding[kExec] == Rounding::Ordered || m.control == Rounding::Ordered;
        word.decided_by_rounding = !word.decided_by_order && std::max(m.s_rounding[kExec], m.control) != Rounding::Exact;
        const auto found = memory.written.find(address);
        if (found == memory.written.end() && memory.written.size() >= memory.most_written) {
            m.fault = RunStatus::TooLarge;
            return true;
        }
        // Another thread read the word (on the card, before or after this write), wrote another
        // value to it (which one stays depends on the threads' order), or changed it by atomics.
        const u32 reader = ReaderOf(memory, address);
        const bool other = found != memory.written.end() && found->second.writer != m.writer;
        if ((reader != 0 && reader != m.writer + 1) ||
            (other && (found->second.atomic != 0 || found->second.value != value))) {
            ++memory.cross_thread;
            memory.cross_address = address;
        }
        memory.written.insert_or_assign(address, word);
    }
    return true;
}

// A float as a 16-bit float, rounded to the nearest (ties to even), as GLSL's packHalf2x16.
u32 FloatToHalf(float value) {
    const u32 bits = U(value);
    const u32 sign = (bits >> 16) & 0x8000;
    const u32 exponent = (bits >> 23) & 0xFF;
    u32 mantissa = bits & 0x7FFFFF;
    if (exponent == 255) {
        return sign | 0x7C00 | (mantissa != 0 ? 0x200 : 0); // infinity, or a quiet not-a-number
    }
    const s32 e = static_cast<s32>(exponent) - 127 + 15;
    if (e >= 31) {
        return sign | 0x7C00; // too large: infinity
    }
    if (e <= 0) { // tiny: a subnormal half, or zero
        if (e < -10) {
            return sign;
        }
        mantissa |= 0x800000;
        const u32 shift = static_cast<u32>(14 - e);
        u32 half = mantissa >> shift;
        const u32 rest = mantissa & ((1u << shift) - 1), midpoint = 1u << (shift - 1);
        half += rest > midpoint || (rest == midpoint && (half & 1) != 0) ? 1 : 0;
        return sign | half;
    }
    u32 half = (static_cast<u32>(e) << 10) | (mantissa >> 13);
    const u32 rest = mantissa & 0x1FFF;
    half += rest > 0x1000 || (rest == 0x1000 && (half & 1) != 0) ? 1 : 0; // may carry into the exponent
    return sign | half;
}

// Changes the bits `mask` of one word of the overlay to `bits`, keeping the rest of what the word
// held (a store of 8- or 16-bit parts takes the word first, as no thread's read: the kept bytes
// only pass through; a whole word does not). The conflicts of a store (RunBufferStore), except that
// parts of one word from several threads are none when they do not overlap. False with m.fault set
// when the word cannot be read or the overlay is full.
// `rounding`: of the value and of its place and mask; `value_rounding`: of the value alone (Word);
// `part`: which word of its store it is.
bool MergeWord(Machine& m, u64 address, u32 bits, u32 mask, Rounding rounding, Rounding value_rounding, u8 part,
               u32 offset) {
    ComputeMemory& memory = *m.memory;
    const auto found = memory.written.find(address);
    if (found == memory.written.end() && memory.written.size() >= memory.most_written) {
        m.fault = RunStatus::TooLarge;
        return false;
    }
    u32 old = 0;
    if (mask != 0xFFFFFFFFu) {
        if (found != memory.written.end()) {
            old = found->second.value;
        } else if (const RunStatus status = MemoryWord(memory, address, 0, &old); status != RunStatus::Ok) {
            m.fault = status;
            return false;
        }
    }
    const u32 value = (old & ~mask) | (bits & mask);
    const u32 reader = ReaderOf(memory, address);
    const bool other = found != memory.written.end() && found->second.writer != m.writer;
    const bool disjoint = other && (found->second.parts & mask) == 0;
    if ((reader != 0 && reader != m.writer + 1) ||
        (other && !disjoint && (found->second.atomic != 0 || found->second.value != value || mask != 0xFFFFFFFFu))) {
        ++memory.cross_thread;
        memory.cross_address = address;
    }
    ComputeMemory::Word word{value, disjoint ? ComputeMemory::kManyWriters : m.writer, offset, rounding};
    word.parts = (found != memory.written.end() ? found->second.parts : 0) | mask;
    word.value_rounding = value_rounding;
    word.part = part;
    if (found != memory.written.end() && mask != 0xFFFFFFFFu) { // the other parts' rounding stays
        word.rounding = std::max(word.rounding, found->second.rounding);
        word.value_rounding = std::max(word.value_rounding, found->second.value_rounding);
    }
    word.decided_by_order = m.s_rounding[kExec] == Rounding::Ordered || m.control == Rounding::Ordered;
    word.decided_by_rounding = !word.decided_by_order && std::max(m.s_rounding[kExec], m.control) != Rounding::Exact;
    memory.written.insert_or_assign(address, word);
    return true;
}

// Buffer stores through the buffer's format (buffer_store_format_x to _xyzw), as the translator
// does (gcn_spirv.cpp, EmitFormattedStore): each component converted by the number format (UNORM,
// SNORM, USCALED, SSCALED, rounded to the nearest even; 16-bit floats; else the bits as they are),
// 32-bit components a word each, 8-bit ones packed into the first word and 16-bit ones two to a
// word, merged into what the words held. The packed formats (10-11-11 and the like) write nothing.
bool RunFormattedStore(Machine& m, u32 w0, u32 w1, u32 given, u32 offset) {
    if (m.memory == nullptr) {
        return false;
    }
    const BufferAccess access = Access(m, w0, w1);
    if (!m.Active()) {
        return true;
    }
    if (!access.in_range) {
        if (m.result == Rounding::Ordered) {
            m.memory->cut_by_order.insert(offset);
        }
        return true;
    }
    const u32 desc_reg = ((w1 >> 16) & 0x1F) * 4, vdata = (w1 >> 8) & 0xFF;
    const u32 format_word = m.s[(desc_reg + 3) & 127];
    const u32 data_format = (format_word >> 15) & 0xF, number_format = (format_word >> 12) & 7;
    const u32 nibble = (data_format & 7) * 4;
    const bool low_half = data_format < 8;
    const u32 components = ((low_half ? 0x00212110u : 0x04342444u) >> nibble) & 0xF;
    const u32 width = ((low_half ? 0x00231210u : 0x03323144u) >> nibble) & 0xF; // 1: 8 bits, 2: 16, 3: 32, 4: packed
    const bool is8 = width == 1, is16 = width == 2, is32 = width == 3;
    const u32 written = std::min(components, given);
    const u32 maximum = is8 ? 0xFF : 0xFFFF;
    const float maximum_f = static_cast<float>(maximum), half_f = static_cast<float>(maximum >> 1);
    const float lowest_f = -half_f - 1.0f;
    // NMax/NMin as the translator: a not-a-number becomes the low end.
    const auto clamp = [](float x, float low, float high) { return std::isnan(x) ? low : std::min(std::max(x, low), high); };
    const auto nearest = [](float x) { return std::nearbyint(x); }; // the default rounding: to the nearest even
    u32 low_bits = 0, low_mask = 0, high_bits = 0, high_mask = 0;
    Rounding parts = Rounding::Exact;       // of the converted parts, with their place and mask
    Rounding parts_value = Rounding::Exact; // of the converted parts alone
    const u64 aligned = access.address & ~3ull;
    for (u32 i = 0; i < given; ++i) {
        const u32 value = m.v[(vdata + i) & 255];
        const Rounding own = std::max(m.v_rounding[(vdata + i) & 255], m.result);
        if (is32) {
            if (i < written) {
                const u64 address = aligned + 4ull * i;
                if (address < m.memory->low || address + 4 > m.memory->high) {
                    m.fault = RunStatus::BadMemory;
                    return true;
                }
                if (!MergeWord(m, address, value, 0xFFFFFFFFu, own, m.v_rounding[(vdata + i) & 255],
                               static_cast<u8>(i), offset)) {
                    return true;
                }
            }
            continue;
        }
        const float f = F(value);
        u32 converted = value;
        switch (number_format) {
        case 0: converted = static_cast<u32>(nearest(clamp(f, 0.0f, 1.0f) * maximum_f)); break;
        case 1: converted = static_cast<u32>(static_cast<s32>(nearest(clamp(f, -1.0f, 1.0f) * half_f))); break;
        case 6: // no zero: the inverse of (2x + 1) / maximum
            converted = static_cast<u32>(static_cast<s32>(nearest((clamp(f, -1.0f, 1.0f) * maximum_f - 1.0f) * 0.5f)));
            break;
        case 2: converted = static_cast<u32>(clamp(f, 0.0f, maximum_f)); break;
        case 3: converted = static_cast<u32>(static_cast<s32>(clamp(f, lowest_f, half_f))); break;
        case 7: converted = is16 ? FloatToHalf(f) : value; break;
        default: break;
        }
        // An integer made from a float: exact only when the float is.
        const auto as_integer = [](Rounding r) {
            return r == Rounding::Exact ? Rounding::Exact : r == Rounding::Ordered ? Rounding::Ordered : Rounding::Rounded;
        };
        parts = std::max(parts, as_integer(own));
        parts_value = std::max(parts_value, as_integer(m.v_rounding[(vdata + i) & 255]));
        const u32 shift = is8 ? 8 * i : 16 * (i & 1);
        const u32 mask = i < written ? maximum << shift : 0;
        const u32 bits = ((converted & maximum) << shift) & mask;
        if (i < 2 || is8) {
            low_bits |= bits;
            low_mask |= mask;
        } else if (is16) {
            high_bits |= bits;
            high_mask |= mask;
        }
    }
    const u32 place = static_cast<u32>(access.address & 3) * 8; // a 1- or 2-byte element inside its word
    low_bits <<= place;
    low_mask <<= place;
    high_bits <<= place;
    high_mask <<= place;
    for (u32 n = 0; n < 2; ++n) {
        const u32 bits = n == 0 ? low_bits : high_bits, mask = n == 0 ? low_mask : high_mask;
        if ((!is8 && !is16) || mask == 0 || (n == 1 && !is16)) {
            continue;
        }
        const u64 address = aligned + 4ull * n;
        if (address < m.memory->low || address + 4 > m.memory->high) {
            m.fault = RunStatus::BadMemory;
            return true;
        }
        // A whole word is the thread's own and can be compared as a set at a place the threads'
        // order gave; parts of a word may pair with other threads' parts by that order: those
        // keep the place's rounding (and are left out when it is Ordered).
        const Rounding own_value = mask == 0xFFFFFFFFu ? parts_value : parts;
        if (!MergeWord(m, address, bits, mask, parts, own_value, static_cast<u8>(n), offset)) {
            return true;
        }
    }
    return true;
}

// The buffer atomics the translator handles (MUBUF numbering; gcn_spirv.cpp, EmitBufferStore).
bool IsAtomic(u32 op) {
    using namespace Mubuf;
    return op == kBufferAtomicSwap || op == kBufferAtomicAdd || op == kBufferAtomicSub ||
           (op >= kBufferAtomicSmin && op <= kBufferAtomicXor);
}

// A buffer atomic (buffer_atomic_add and the like), in a compute run only: a read-modify-write of
// one word of the overlay, with the translator's rules (the address of a load, its two low bits
// ignored; nothing for a lane that is off or outside the descriptor's range). With glc (bit 14)
// the old value comes back in vdata; a lane outside the range gets 0.
// On the card the threads meet in any order: the final value of add, sub, min, max, and, or and
// xor does not depend on it, but the old value each thread gets back does, so it is Ordered, and
// so is the word a swap leaves.
bool RunBufferAtomic(Machine& m, u32 w0, u32 w1, u32 offset) {
    using namespace Mubuf;
    if (m.memory == nullptr) {
        return false; // only a compute run has memory of its own to write
    }
    const u32 op = (w0 >> 18) & 0x7F;
    const bool returns = ((w0 >> 14) & 1) != 0;
    const u32 vdata = (w1 >> 8) & 0xFF;
    const BufferAccess access = Access(m, w0, w1);
    if (!m.Active()) {
        return true;
    }
    if (!access.in_range) {
        if (m.result == Rounding::Ordered) {
            m.memory->cut_by_order.insert(offset);
        }
        if (returns) {
            m.SetV(vdata, 0);
        }
        return true;
    }
    ComputeMemory& memory = *m.memory;
    const u64 address = access.address & ~3ull;
    const auto found = memory.written.find(address);
    if (found == memory.written.end() && memory.written.size() >= memory.most_written) {
        m.fault = RunStatus::TooLarge;
        return true;
    }
    u32 old = 0;
    if (found != memory.written.end()) {
        old = found->second.value;
    } else if (const RunStatus status = MemoryWord(memory, address, 0, &old); status != RunStatus::Ok) {
        m.fault = status; // the first value is an input like any other, read by no thread in particular
        return true;
    }
    // Atomics of several threads on a word are what atomics are for; a plain write or read of it by
    // another thread is not.
    const u32 reader = ReaderOf(memory, address);
    if ((reader != 0 && reader != m.writer + 1) ||
        (found != memory.written.end() && found->second.atomic == 0 && found->second.writer != m.writer)) {
        ++memory.cross_thread;
        memory.cross_address = address;
    }
    const u32 value = m.v[vdata];
    u32 now = 0;
    switch (op) {
    case kBufferAtomicSwap: now = value; break;
    case kBufferAtomicAdd: now = old + value; break;
    case kBufferAtomicSub: now = old - value; break;
    case kBufferAtomicSmin: now = static_cast<s32>(old) < static_cast<s32>(value) ? old : value; break;
    case kBufferAtomicUmin: now = old < value ? old : value; break;
    case kBufferAtomicSmax: now = static_cast<s32>(old) > static_cast<s32>(value) ? old : value; break;
    case kBufferAtomicUmax: now = old > value ? old : value; break;
    case kBufferAtomicAnd: now = old & value; break;
    case kBufferAtomicOr: now = old | value; break;
    default: now = old ^ value; break; // kBufferAtomicXor
    }
    ComputeMemory::Word word;
    word.value = now;
    word.writer = found == memory.written.end() || found->second.writer == m.writer ? m.writer
                                                                                     : ComputeMemory::kManyWriters;
    word.offset = offset;
    // The operand's rounding and its address's (m.result), and what the word already had.
    const Rounding operand = std::max(m.v_rounding[vdata], m.result);
    word.rounding = op == kBufferAtomicSwap ? Rounding::Ordered
                    : found != memory.written.end() ? std::max(found->second.rounding, operand)
                                                    : operand;
    word.atomic = static_cast<u8>(op);
    word.value_rounding = m.v_rounding[vdata];
    word.decided_by_order = m.s_rounding[kExec] == Rounding::Ordered || m.control == Rounding::Ordered ||
                            (found != memory.written.end() && found->second.decided_by_order);
    word.decided_by_rounding = !word.decided_by_order &&
                               (std::max(m.s_rounding[kExec], m.control) != Rounding::Exact ||
                                (found != memory.written.end() && found->second.decided_by_rounding));
    memory.written.insert_or_assign(address, word);
    if (returns) {
        m.result = Rounding::Ordered;
        m.SetV(vdata, old);
    }
    return true;
}

// The group's shared memory (LDS) in a compute run, as the translator does (gcn_spirv.cpp,
// EmitShared): words addressed by byte offsets (the two-place forms count their offsets in words),
// clamped to the last word. Reads and writes only; a write by a lane that is off does nothing.
// A thread reading what another wrote, or writing what another read or wrote, is a conflict: no
// barrier is followed yet, so the order would not be the card's.
bool RunShared(Machine& m, u32 w0, u32 w1) {
    using namespace Ds;
    ComputeMemory* memory = m.memory;
    if (memory == nullptr || memory->lds.empty()) {
        return false;
    }
    const u32 op = (w0 >> 18) & 0xFF, offset0 = w0 & 0xFF, offset1 = (w0 >> 8) & 0xFF;
    const u32 addr = w1 & 0xFF, data0 = (w1 >> 8) & 0xFF, data1 = (w1 >> 16) & 0xFF, dst = w1 >> 24;
    const u32 words = static_cast<u32>(memory->lds.size());
    const u32 base = m.v[addr], at = base + (w0 & 0xFFFF);
    const auto index = [&](u32 byte_offset, u32 extra) { return std::min((byte_offset >> 2) + extra, words - 1); };
    // Where it reads or writes, and whether the lane is on: an integer use of their values.
    const auto taint = [](Rounding r) {
        return r == Rounding::Ordered ? Rounding::Ordered : r == Rounding::Exact ? Rounding::Exact : Rounding::Rounded;
    };
    const Rounding place = std::max({m.result, taint(m.v_rounding[addr]), taint(m.s_rounding[kExec])});
    const u32 me = m.writer + 1;
    const auto conflict = [&] {
        ++memory->cross_thread;
        memory->cross_address = 0; // not an address of the game's memory
    };
    const auto write = [&](u32 i, u32 data) {
        const u32 value = m.v[data & 255];
        if ((memory->lds_reader[i] != 0 && memory->lds_reader[i] != me) ||
            (memory->lds_writer[i] != 0 && memory->lds_writer[i] != me && memory->lds[i] != value)) {
            conflict();
        }
        memory->lds[i] = value;
        memory->lds_rounding[i] = std::max(m.v_rounding[data & 255], place);
        memory->lds_writer[i] = me;
    };
    const auto read = [&](u32 i) {
        if (m.Active()) {
            if (memory->lds_writer[i] != 0 && memory->lds_writer[i] != me) {
                conflict();
            }
            u32& reader = memory->lds_reader[i];
            reader = reader == 0 || reader == me ? me : ComputeMemory::kManyReaders;
        }
        m.result = std::max(memory->lds_rounding[i], place);
        return memory->lds[i];
    };
    switch (op) {
    case kDsWriteB32:
    case kDsWriteB64:
        if (m.Active()) {
            write(index(at, 0), data0);
            if (op == kDsWriteB64) {
                write(index(at, 1), data0 + 1);
            }
        }
        return true;
    case kDsWrite2B32:
    case kDsWrite2st64B32:
    case kDsWrite2B64:
    case kDsWrite2st64B64: {
        // Two values at the address plus each offset, counted in the value's size (4 or 8 bytes),
        // and 64 times that for the st64 forms.
        const bool wide = op == kDsWrite2B64 || op == kDsWrite2st64B64;
        const u32 step = (wide ? 2 : 1) * (op == kDsWrite2st64B32 || op == kDsWrite2st64B64 ? 64 : 1);
        if (m.Active()) {
            write(index(base, offset0 * step), data0);
            write(index(base, offset1 * step), data1);
            if (wide) {
                write(index(base, offset0 * step + 1), data0 + 1);
                write(index(base, offset1 * step + 1), data1 + 1);
            }
        }
        return true;
    }
    case kDsReadB32: {
        const u32 value = read(index(at, 0));
        m.SetV(dst, value);
        return true;
    }
    case kDsReadB64:
    case kDsRead2B32:
    case kDsRead2st64B32: {
        const bool two_places = op != kDsReadB64;
        const u32 step = op == kDsRead2st64B32 ? 64 : 1;
        const u32 first = read(two_places ? index(base, offset0 * step) : index(at, 0));
        const Rounding first_rounding = m.result;
        const u32 second = read(two_places ? index(base, offset1 * step) : index(at, 1));
        const Rounding second_rounding = m.result;
        m.result = first_rounding;
        m.SetV(dst, first);
        m.result = second_rounding;
        m.SetV(dst + 1, second);
        return true;
    }
    case kDsRead2B64:
    case kDsRead2st64B64: { // two 64-bit values, offsets in 8 bytes (64 times that for st64)
        const u32 step = op == kDsRead2st64B64 ? 128 : 2;
        const u32 places[4] = {offset0 * step, offset0 * step + 1, offset1 * step, offset1 * step + 1};
        u32 values[4];
        Rounding roundings[4];
        for (u32 i = 0; i < 4; ++i) {
            values[i] = read(index(base, places[i]));
            roundings[i] = m.result;
        }
        for (u32 i = 0; i < 4; ++i) {
            m.result = roundings[i];
            m.SetV(dst + i, values[i]);
        }
        return true;
    }
    default: return false; // the shared memory's atomics: not yet
    }
}

// The global store's append and consume (ds_append, ds_consume with the gds bit), as the
// translator does (gcn_spirv.cpp, EmitShared): the counter at byte (M0 >> 16) + offset counts the
// active lanes (one) in or out, and the lane gets back what it held before: a place handed out by
// the threads' order, so Ordered. The counters are the run's own copy (ComputeMemory::global_store).
bool RunGlobalCounter(Machine& m, u32 w0, u32 w1) {
    const u32 op = (w0 >> 18) & 0xFF;
    if (m.memory == nullptr || m.memory->global_store.empty() || (op != Ds::kDsAppend && op != Ds::kDsConsume)) {
        return false;
    }
    std::vector<u32>& store = m.memory->global_store;
    const u32 index = std::min<u32>(((m.s[kM0] >> 16) + (w0 & 0xFFFF)) >> 2, static_cast<u32>(store.size() - 1));
    u32 before = 0;
    if (m.Active()) {
        before = store[index];
        store[index] = op == Ds::kDsAppend ? before + 1 : before - 1;
        m.memory->global_used.insert(index);
        if (std::max(m.s_rounding[kExec], m.control) != Rounding::Exact) {
            m.memory->global_by_rounding.insert(index); // whether this thread counts may differ on the card
        }
    }
    m.result = Rounding::Ordered;
    m.SetV(w1 >> 24, before);
    return true;
}

bool RunPixelImage(Machine& m, u32 w0, u32 w1) {
    const u32 op = (w0 >> 18) & 0x7F;
    const u32 mask = (w0 >> 8) & 0xF, address = w1 & 0xFF, data = (w1 >> 8) & 0xFF;
    const u32 image = ((w1 >> 16) & 0x1F) * 4, sampler = ((w1 >> 21) & 0x1F) * 4;
    PixelImageOp operation;
    switch (op) {
    case Mimg::kImageLoad: operation = PixelImageOp::Load; break;
    case Mimg::kImageLoadMip: operation = PixelImageOp::LoadMip; break;
    case Mimg::kImageGather4Lz:
        if (std::popcount(mask) != 1) {
            return false;
        }
        operation = PixelImageOp::GatherLz;
        break;
    case Mimg::kImageStore:
        if (mask != 0xF) {
            return false;
        }
        operation = PixelImageOp::Store;
        break;
    default: return false;
    }
    if (image + 8 > 128 || m.pixel->image_access == nullptr) {
        return false;
    }
    if (!m.Active()) {
        return true;
    }
    const bool gather = operation == PixelImageOp::GatherLz;
    const PixelImageAccess access{
        operation, m.s + image, gather ? m.s + sampler : nullptr,
        {m.v[address], m.v[(address + 1) & 255], operation == PixelImageOp::LoadMip ? m.v[(address + 2) & 255] : 0},
        mask};
    u32 values[4] = {};
    if (operation == PixelImageOp::Store) {
        for (u32 i = 0; i < 4; ++i) {
            values[i] = m.v[(data + i) & 255];
        }
    }
    if (!m.pixel->image_access(m.pixel->image_context, access, values)) {
        m.fault = RunStatus::BadMemory;
        return true;
    }
    if (operation != PixelImageOp::Store) {
        for (u32 i = 0, next = 0; i < 4; ++i) {
            if (gather || ((mask >> i) & 1) != 0) {
                m.SetV(data + next++, values[i]);
            }
        }
    }
    return true;
}

bool RunPixelInterp(Machine& m, u32 word) {
    const u32 op = (word >> 16) & 3, attribute = (word >> 10) & 0x3F, channel = (word >> 8) & 3;
    if (attribute >= 32 || op > Vintrp::kVInterpP2F32) {
        return false;
    }
    if (op == Vintrp::kVInterpP2F32) { // the caller supplies the final interpolated value
        m.SetF((word >> 18) & 0xFF, m.pixel->attributes[attribute][channel]);
    }
    return true;
}

// v_readlane_b32 and v_writelane_b32 (VOP2), as the translator models them (gcn_spirv.cpp,
// EmitLane): programs park scalar registers in the lanes of a vector register; with one lane
// modelled, each (register, lane) pair is a variable of its own, 0 until written. Only lanes given
// as constants are known.
bool RunLane(Machine& m, bool write, u32 d, u32 source, u32 lane_code) {
    if (lane_code < 128 || lane_code > 191) {
        return false;
    }
    const u32 lane = lane_code - 128;
    if (write) {
        m.lane_slots[((d & 255) << 8) | lane] = {m.Operand(source), m.result};
        return true;
    }
    if (source < 256) {
        return false;
    }
    const auto found = m.lane_slots.find(((source - 256) << 8) | lane);
    const Machine::LaneSlot slot = found != m.lane_slots.end() ? found->second : Machine::LaneSlot{0, Rounding::Exact};
    m.result = std::max(slot.rounding, m.control);
    m.SetS(d, slot.value);
    return true;
}

// An instruction's distance from the program's start, in bytes; 0 inside a subroutine.
u32 OffsetOf(const Machine& m, const u32* at) {
    const s64 distance = (at - m.start) * 4;
    return distance >= 0 && distance < (1 << 20) ? static_cast<u32>(distance) : 0;
}

RunReport Run(Machine& m) {
    RunReport report;
    const bool checked = m.compute || m.pixel != nullptr;
    while (report.steps < m.step_limit) {
        ++report.steps;
        const u32* at = m.pc;
        const u32 w = *m.pc++;
        m.literal_read = false;
        m.result = checked ? std::max(SourceRounding(m, w), m.control) : Rounding::Exact;
        bool known = true;
        const u32 top6 = w >> 26;

        if ((w >> 23) == 0b101111111) { // SOPP
            const u32 op = (w >> 16) & 0x7F;
            const s32 imm = static_cast<s16>(w & 0xFFFF);
            bool taken = false;
            switch (op) {
            case Sopp::kSNop:
            case Sopp::kSWaitcnt: break;
            case Sopp::kSBarrier:
                known = !checked; // threads run one after another: a barrier cannot be kept
                break;
            case 13: case 14: case 15: case 16: case 17: case 19: case 20: case 21: case 22:
                break; // talk to the GPU's scheduler and debugger only (see gcn_spirv.cpp)
            case Sopp::kSEndpgm:
                report.status = checked || m.have_position ? RunStatus::Ok : RunStatus::NoPosition;
                return report;
            case Sopp::kSBranch: taken = true; break;
            case Sopp::kSCbranchScc0: taken = !m.scc; break;
            case Sopp::kSCbranchScc1: taken = m.scc; break;
            case Sopp::kSCbranchVccz: taken = m.Pair(kVcc) == 0; break;
            case Sopp::kSCbranchVccnz: taken = m.Pair(kVcc) != 0; break;
            case Sopp::kSCbranchExecz: taken = m.Pair(kExec) == 0; break;
            case Sopp::kSCbranchExecnz: taken = m.Pair(kExec) != 0; break;
            default: known = false; break;
            }
            // A branch on SCC or VCC: from here on the path depends on what decided it. A branch on
            // EXEC (execz, execnz) only skips a block where the lane is off, and EXEC's rounding
            // already reaches everything the block computes and stores: it decides nothing more,
            // and taking it as control would class every later difference as rounding for good.
            if (checked && op >= Sopp::kSCbranchScc0 && op <= Sopp::kSCbranchVccnz) {
                const Rounding condition = op <= Sopp::kSCbranchScc1 ? m.scc_rounding : m.s_rounding[kVcc];
                m.control = std::max(m.control, condition);
            }
            if (taken) {
                m.pc += imm;
            }
        } else if ((w >> 23) == 0b101111110) {
            known = RunSopc(m, (w >> 16) & 0x7F, w & 0xFF, (w >> 8) & 0xFF);
        } else if ((w >> 23) == 0b101111101) {
            known = RunSop1(m, (w >> 8) & 0xFF, (w >> 16) & 0x7F, w & 0xFF);
        } else if ((w >> 28) == 0b1011) {
            known = RunSopk(m, (w >> 23) & 0x1F, (w >> 16) & 0x7F, static_cast<s16>(w & 0xFFFF));
        } else if ((w >> 30) == 0b10) {
            known = RunSop2(m, (w >> 23) & 0x7F, (w >> 16) & 0x7F, w & 0xFF, (w >> 8) & 0xFF);
        } else if ((w >> 27) == 0b11000) {
            known = RunSmrd(m, w);
        } else if (top6 == 0b110100) {
            const u32 w1 = *m.pc++;
            known = RunVop3(m, w, w1);
        } else if (top6 == 0b111000 || top6 == 0b111010) {
            const u32 w1 = *m.pc++;
            const u32 op = (w >> 18) & 0x7F;
            const u32 store_words = top6 == 0b111000 ? StoreWords(op) : 0;
            const bool formatted_store =
                top6 == 0b111000 && op >= Mubuf::kBufferStoreFormatX && op <= Mubuf::kBufferStoreFormatXyzw;
            known = store_words != 0      ? RunBufferStore(m, w, w1, store_words, OffsetOf(m, at))
                    : formatted_store     ? RunFormattedStore(m, w, w1, op - Mubuf::kBufferStoreFormatX + 1,
                                                              OffsetOf(m, at))
                    : top6 == 0b111000 && IsAtomic(op) ? RunBufferAtomic(m, w, w1, OffsetOf(m, at))
                                                       : RunBufferLoad(m, w, w1, top6 == 0b111010);
        } else if (m.compute && (top6 == 0b111110 || top6 == 0b111100)) {
            known = false; // exports and textures: not in what a compute check covers yet
        } else if (m.pixel != nullptr && top6 == 0b111110) {
            ++m.pc;
            known = ((w >> 4) & 0x3F) == 9; // the null export of an attachmentless draw
        } else if (m.pixel != nullptr && top6 == 0b111100) {
            const u32 w1 = *m.pc++;
            known = RunPixelImage(m, w, w1);
        } else if (m.pixel != nullptr && top6 == 0b110010) {
            known = RunPixelInterp(m, w);
        } else if (m.pixel != nullptr && top6 == 0b110110) {
            const u32 w1 = *m.pc++;
            known = ((w >> 17) & 1) != 0 && ((w >> 18) & 0xFF) == Ds::kDsAppend && RunGlobalCounter(m, w, w1);
        } else if (top6 == 0b111110) { // EXP
            const u32 w1 = *m.pc++;
            const u32 target = (w >> 4) & 0x3F;
            if (m.Active() && target == kExportPosition0) {
                for (u32 i = 0; i < 4; ++i) {
                    if ((w >> i) & 1) {
                        m.position[i] = F(m.v[(w1 >> (8 * i)) & 0xFF]);
                    }
                }
                m.have_position = true;
            } else if (m.Active() && target >= kExportParameter0) { // what the pixel program is handed
                for (u32 i = 0; i < 4; ++i) {
                    m.parameters[target - kExportParameter0][i] =
                        (w >> i) & 1 ? F(m.v[(w1 >> (8 * i)) & 0xFF]) : 0.0f;
                }
                m.parameter_mask |= 1u << (target - kExportParameter0);
            }
        } else if (top6 == 0b111100) { // MIMG: a texture read; no textures here yet
            const u32 w1 = *m.pc++;
            const u32 vdata = (w1 >> 8) & 0xFF;
            for (u32 i = 0, n = 0; i < 4; ++i) {
                if ((w >> (8 + i)) & 1) {
                    m.SetV(vdata + n++, 0);
                }
            }
        } else if (m.compute && top6 == 0b110110) { // the global store, or the group's shared memory
            const u32 w1 = *m.pc++;
            known = ((w >> 17) & 1) != 0 ? RunGlobalCounter(m, w, w1) : RunShared(m, w, w1);
        } else if (top6 == 0b110010 || top6 == 0b110110) {
            known = false; // interpolation and local data share: not in vertex programs
        } else if ((w >> 31) == 0 && (w & 0x1FF) == 249) { // VOP1, VOPC or VOP2 with an SDWA word
            const u32 word = *m.pc++;
            known = RunSdwa(m, w, word, (w >> 25) == 0b0111111 ? 1 : (w >> 25) == 0b0111110 ? 2 : 3);
        } else if ((w >> 25) == 0b0111111) {
            known = RunVop1(m, (w >> 9) & 0xFF, (w >> 17) & 0xFF, m.Operand(w & 0x1FF));
        } else if ((w >> 25) == 0b0111110) {
            known = RunCompare(m, (w >> 17) & 0xFF, m.Operand(w & 0x1FF), m.v[(w >> 9) & 0xFF], kVcc);
        } else if ((w >> 31) == 0) {
            const u32 op = (w >> 25) & 0x3F;
            if (op == Vop2::kVReadlaneB32 || op == Vop2::kVWritelaneB32) {
                known = RunLane(m, op == Vop2::kVWritelaneB32, (w >> 17) & 0xFF, w & 0x1FF, (w >> 9) & 0xFF);
            } else {
                m.source0 = w & 0x1FF;
                known = RunVop2(m, op, (w >> 17) & 0xFF, m.Operand(w & 0x1FF), m.v[(w >> 9) & 0xFF]);
            }
        } else {
            known = false;
        }

        if (!known || m.fault != RunStatus::Ok) {
            report.status = !known ? RunStatus::UnknownInstruction : m.fault;
            report.word = w;
            report.offset = OffsetOf(m, at);
            return report;
        }
    }
    report.status = RunStatus::StepLimit;
    return report;
}

} // namespace

RunReport RunVertexProgram(u64 program, const u32 user_data[16], u32 vertex_id, u32 instance_id,
                           float position[4], float (*parameters)[4], u32* parameter_mask,
                           ComputeMemory* memory) {
    RunReport report;
    if (!Readable(program, 8)) {
        report.status = RunStatus::BadMemory;
        return report;
    }
    Machine m;
    m.memory = memory;
    std::memcpy(m.s, user_data, 16 * sizeof(u32));
    m.s[kExec] = 1;
    m.v[0] = vertex_id;
    m.v[1] = instance_id;
    m.v[2] = instance_id;
    m.v[3] = instance_id;
    m.pc = m.start = reinterpret_cast<const u32*>(program);
    report = Run(m);
    std::memcpy(position, m.position, sizeof(m.position));
    if (parameters != nullptr && parameter_mask != nullptr) {
        std::memcpy(parameters, m.parameters, sizeof(m.parameters));
        *parameter_mask = m.parameter_mask;
    }
    return report;
}

size_t ComputeMemory::Page::FirstDifferentWord(std::span<const u32> card, u32 first) const {
    for (size_t i = 0; i < card.size(); ++i) {
        const size_t index = first + i;
        if ((read[index / 64] & (1ull << (index % 64))) != 0 && words[index] != card[i]) {
            return i;
        }
    }
    return card.size();
}

RunStatus ReadComputeMemory(ComputeMemory& memory, u64 address, void* out, u32 bytes) {
    u8* to = static_cast<u8*>(out);
    for (u32 i = 0; i < bytes;) {
        const u64 at = address + i;
        const u32 shift = static_cast<u32>(at & 3);
        const u32 take = 4 - shift < bytes - i ? 4 - shift : bytes - i;
        u32 word = 0;
        if (const RunStatus status = MemoryWord(memory, at & ~3ull, 0, &word); status != RunStatus::Ok) {
            return status;
        }
        std::memcpy(to + i, reinterpret_cast<const u8*>(&word) + shift, take);
        i += take;
    }
    return RunStatus::Ok;
}

RunReport RunComputeThread(const ComputeRun& run, const u32 group[3], const u32 thread[3], u32 writer,
                           ComputeMemory& memory) {
    RunReport report;
    if (!Readable(run.program, 8)) {
        report.status = RunStatus::BadMemory;
        return report;
    }
    // The group's shared memory: set anew when a thread of another group starts.
    if (!memory.lds_set || memory.lds_group[0] != group[0] || memory.lds_group[1] != group[1] ||
        memory.lds_group[2] != group[2]) {
        const u32 words = run.shared_words != 0 ? run.shared_words : 8192;
        memory.lds.assign(words, 0);
        memory.lds_writer.assign(words, 0);
        memory.lds_reader.assign(words, 0);
        memory.lds_rounding.assign(words, Rounding::Exact);
        std::memcpy(memory.lds_group, group, sizeof(memory.lds_group));
        memory.lds_set = true;
    }
    Machine m;
    m.memory = &memory;
    m.compute = true;
    m.writer = writer;
    m.step_limit = run.step_limit;
    // What the GPU hands a compute thread: the user data in s0..s15, then the group's number
    // along each axis asked for (x, y, z, only those asked for, one after the other) from the
    // first system register on; the thread's place in v0..v2.
    std::memcpy(m.s, run.user_data, 16 * sizeof(u32));
    u32 next = run.first_system_register;
    for (u32 k = 0; k < 3; ++k) {
        if (((run.group_number_axes >> k) & 1) != 0) {
            m.s[next++ & 127] = group[k];
        }
    }
    m.s[kExec] = 1;
    m.v[0] = thread[0];
    m.v[1] = thread[1];
    m.v[2] = thread[2];
    m.lane = (thread[0] + run.threads[0] * (thread[1] + run.threads[1] * thread[2])) & 63;
    m.pc = m.start = reinterpret_cast<const u32*>(run.program);
    return Run(m);
}

RunReport RunPixelFragment(const PixelRun& run, u32 writer, ComputeMemory& memory) {
    if (!Readable(run.program, 8)) {
        return {RunStatus::BadMemory};
    }
    Machine m;
    m.memory = &memory;
    m.pixel = &run;
    m.writer = writer;
    m.step_limit = run.step_limit;
    std::memcpy(m.s, run.user_data, sizeof(run.user_data));
    std::memcpy(m.v, run.initial_vgprs, sizeof(run.initial_vgprs));
    m.s[kExec] = 1;
    m.pc = m.start = reinterpret_cast<const u32*>(run.program);
    return Run(m);
}

const char* StatusName(RunStatus status) {
    switch (status) {
    case RunStatus::Ok: return "ok";
    case RunStatus::UnknownInstruction: return "instruction not implemented";
    case RunStatus::BadMemory: return "read of unmapped memory";
    case RunStatus::StepLimit: return "step limit";
    case RunStatus::NoPosition: return "no position exported";
    case RunStatus::TooLarge: return "read or wrote more memory than a compute check holds";
    }
    return "?";
}

namespace {
// Instruction formats in the order Run() tells them apart, with where each keeps its opcode.
constexpr struct {
    const char* name;
    u32 shift, mask;
} kFormats[] = {{"?", 0, 0},        {"SOPP", 16, 0x7F}, {"SOPC", 16, 0x7F},  {"SOP1", 8, 0xFF},
                {"SOPK", 23, 0x1F}, {"SOP2", 23, 0x7F}, {"SMRD", 22, 0x1F},  {"VOP3", 17, 0x1FF},
                {"MUBUF", 18, 0x7F}, {"MTBUF", 16, 7},  {"EXP", 4, 0x3F},    {"MIMG", 18, 0x7F},
                {"VINTRP", 16, 3},  {"DS", 18, 0xFF},   {"VOP1", 9, 0xFF},   {"VOPC", 17, 0xFF},
                {"VOP2", 25, 0x3F}};

u32 FormatOf(u32 w) {
    const u32 top6 = w >> 26;
    if ((w >> 23) == 0b101111111) return 1;
    if ((w >> 23) == 0b101111110) return 2;
    if ((w >> 23) == 0b101111101) return 3;
    if ((w >> 28) == 0b1011) return 4;
    if ((w >> 30) == 0b10) return 5;
    if ((w >> 27) == 0b11000) return 6;
    if (top6 == 0b110100) return 7;
    if (top6 == 0b111000) return 8;
    if (top6 == 0b111010) return 9;
    if (top6 == 0b111110) return 10;
    if (top6 == 0b111100) return 11;
    if (top6 == 0b110010) return 12;
    if (top6 == 0b110110) return 13;
    if ((w >> 25) == 0b0111111) return 14;
    if ((w >> 25) == 0b0111110) return 15;
    if ((w >> 31) == 0) return 16;
    return 0;
}
} // namespace

u32 InstructionClass(u32 word) {
    const u32 format = FormatOf(word);
    return (format << 16) | ((word >> kFormats[format].shift) & kFormats[format].mask);
}

void InstructionClassName(u32 instruction_class, char* out, size_t size) {
    const u32 format = instruction_class >> 16;
    std::snprintf(out, size, "%s %u", format < std::size(kFormats) ? kFormats[format].name : "?",
                  instruction_class & 0xFFFF);
}

} // namespace Gcn
