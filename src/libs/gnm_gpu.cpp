// SPDX-License-Identifier: GPL-3.0-or-later
#include "libs/gnm_gpu.h"

#include <atomic>
#include <cstring>
#include <deque>
#include <functional>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#include <intrin.h>
#include <windows.h>

#include "base/log.h"
#include "core/replay.h"
#include "core/runtime.h"
#include "gpu/gcn_spirv.h"
#include "gpu/geometry_view.h"
#include "gpu/renderer.h"
#include "host/presenter.h"
#include "kernel/equeue.h"
#include "kernel/time.h"
#include "libs/gnm_census.h"
#include "libs/gnm_pm4.h"
#include "libs/videoout.h"

// Packet layouts used here (body words after the header; facts of the GPU's command set):
//
//   WRITE_DATA      [0] control: bits 8..11 destination (1, 5 = memory), bit 16 = all data words
//                       go to one address; [1] address low, [2] address high; [3..] data
//   EVENT_WRITE_EOP [0] event; [1] address low; [2] address high (bits 0..15), bits 24..25
//                       interrupt select (0 = none), bits 29..31 what to write (1 = 32-bit data,
//                       2 = 64-bit data, 3 = GPU clock, 4 = performance counter); [3] data low,
//                       [4] data high
//   EVENT_WRITE_EOS [0] event; [1] address low; [2] address high (bits 0..15), bits 29..31
//                       command (2 = write the 32-bit word that follows); [3] data
//   RELEASE_MEM     [0] event; [1] bits 24..26 interrupt select, bits 29..31 what to write (as
//                       EOP); [2] address low, [3] address high; [4] data low, [5] data high
//   COPY_DATA       [0] bits 0..3 source (1 = memory, 5 = the value itself, 9 = GPU clock),
//                       bits 8..11 destination (1, 5 = memory), bit 16 = 64 bits;
//                       [1] source low, [2] source high; [3] destination low, [4] high
//   DMA_DATA        [0] bits 20..21 destination (0 = memory), bits 29..30 source (0 = memory,
//                       2 = the value in [1]); [1] source low or value, [2] source high;
//                       [3] destination low, [4] high; [5] bits 0..20 byte count
//   INDIRECT_BUFFER [0] address low, [1] address high (bits 0..15), [2] bits 0..19 word count
//   WAIT_REG_MEM    the GPU waits for a memory word to take a value. This GPU finishes
//                   everything at once, so the renderer only counts the waits not yet met
//                   (OnPacket in renderer.cpp); with gpu_honor_waits it also waits for the word.
namespace Gpu {
namespace {

constexpr const char* kLog = "gpu";
constexpr u32 kMaxNesting = 8;
constexpr u32 kSmallCardFill = 4096; // gpu_card_fills: fills up to this size are made by the card

struct State {
    std::mutex lock; // one command stream at a time
    std::atomic<bool> picture_release_pending{false};
    std::mutex picture_release_lock;
    std::vector<std::pair<u64, u64>> picture_releases;
    std::condition_variable graphics_wake;
    bool graphics_presenting = false; // a capped flip is waiting outside the walker lock
    std::atomic<u64> graphics_submits{0}, compute_submits{0}, draws{0}, dispatches{0},
        memory_writes{0}, interrupts{0}, flips{0}, unknown_packets{0};
    std::atomic<u64> occlusion_dumps{0}; // EVENT_WRITE ZPASS_DONE counter dumps answered
    // Writes of the command stream that tell the game "the GPU got this far", held back while
    // the card still has to write memory the game can read (Renderer::WritesLate); in the
    // stream's order, under the lock.
    struct Late {
        u64 address, bytes; // the bytes of the game's memory it writes
        u64 sent;           // Renderer::SentCount() when it was held back: it waits for those batches
        std::function<void()> write;
    };
    std::vector<Late> late;
    // gpu_hold_marks: end-of-pipe and end-of-shader writes waiting for the batch with the work
    // before them to be handed to the card (Renderer::FlushCount moves past `held_flushes`).
    std::vector<Late> held;
    u64 held_flushes = 0;
    // gpu_deliver_late: the helper thread that delivers the held-back writes once the card is
    // done, so that the game's call returns at once (on the PS4 the GPU writes them by itself).
    std::condition_variable deliver_wake;
    bool deliver_due = false;
    bool deliver_started = false;
};

State& GetState() {
    static State* state = new State;
    return *state;
}

u64 Address(u32 low, u32 high_bits, u32 high_mask = 0xFFFFFFFFu) {
    return (static_cast<u64>(high_bits & high_mask) << 32) | low;
}

// The game's memory lies between the image area and the end of the arena; anything else in a
// packet is a mistake of ours or a register-style destination we do not model.
bool Writable(u64 address, u64 size) {
    return address >= 0x10000 && address + size > address && address + size <= (1ull << 47);
}

// The command stream being walked (for the log line below): -1 none, 0 graphics, 1 + pipe compute.
std::atomic<int> g_stream_kind{-1};
std::atomic<u32> g_waited_word_writes_logged{0};

// A write of the command stream to a word some WAIT_REG_MEM waited for: who marks it ready.
void NoteWaitedWordWrite(u64 address, u64 value) {
    if (!Renderer::Enabled() || !Renderer::IsWaitedWord(address) ||
        g_waited_word_writes_logged.fetch_add(1, std::memory_order_relaxed) >= 60) {
        return;
    }
    const int kind = g_stream_kind.load(std::memory_order_relaxed);
    LOG_INFO(kLog, "the %s stream writes %#llx to the word at %#llx, which a wait waited for (thread %lu)",
             kind == 0 ? "graphics" : kind > 0 ? "compute" : "(none)", value, address, GetCurrentThreadId());
}

void Write32(u64 address, u32 value) {
    if (!Writable(address, 4)) {
        LOG_WARN(kLog, "skipped a 32-bit write to %#llx", address);
        return;
    }
    std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(value));
    GetState().memory_writes.fetch_add(1, std::memory_order_relaxed);
    if (Renderer::Enabled()) {
        Renderer::NoteWrite(address, sizeof(value));
        NoteWaitedWordWrite(address, value);
    }
}

void Write64(u64 address, u64 value) {
    if (!Writable(address, 8)) {
        LOG_WARN(kLog, "skipped a 64-bit write to %#llx", address);
        return;
    }
    std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(value));
    GetState().memory_writes.fetch_add(1, std::memory_order_relaxed);
    if (Renderer::Enabled()) {
        Renderer::NoteWrite(address, sizeof(value));
        NoteWaitedWordWrite(address, value);
        NoteWaitedWordWrite(address + 4, value >> 32);
    }
}

// gpu_dma_census: the memory-to-memory copies the GPU is asked for, joined into runs (the game
// copies a large block as many packets of up to 2 MiB) and logged when a run of 1 MiB or more ends.
void NoteCopy(u64 from, u64 to, u64 bytes) {
    static u64 run_from = 0, run_to = 0, run_bytes = 0;
    static u32 packets = 0, logged = 0;
    if (run_bytes != 0 && from == run_from + run_bytes && to == run_to + run_bytes) {
        run_bytes += bytes;
        ++packets;
        return;
    }
    if (run_bytes >= (1u << 20) && logged < 400) {
        ++logged;
        LOG_INFO(kLog, "copy census: %llu bytes from %#llx to %#llx in %u packet(s)", run_bytes, run_from, run_to,
                 packets);
    }
    run_from = from;
    run_to = to;
    run_bytes = bytes;
    packets = 1;
}

// gpu_copy_trace: from that second of the run on, the next 60 packets that make the walker wait
// for the card before it copies or reads memory itself (DMA_DATA, COPY_DATA from memory), one
// line each: what is copied from where to where.
void TraceCopy(const char* what, bool compute, u64 from, u64 to, u64 bytes, u32 value) {
    static u32 logged = 0;
    const u32 from_second = Config::Get().gpu_copy_trace;
    if (from_second == 0 || logged >= 60 || Log::Milliseconds() / 1000 < from_second) {
        return;
    }
    ++logged;
    LOG_INFO(kLog, "copy trace %u (%s stream): %s, %llu bytes, from %#llx to %#llx, value %#x", logged,
             compute ? "a compute" : "the graphics", what, bytes, from, to, value);
}

// The time-stamp counter turned into ticks of a clock of `rate` ticks a second.
u64 ClockTicks(u64 rate) {
    static const u64 tsc_rate = Kernel::Time::TscFrequency();
    const u64 now = __rdtsc();
    if (tsc_rate == 0) {
        return now;
    }
    return now / tsc_rate * rate + now % tsc_rate * rate / tsc_rate; // no overflow below 18 GHz
}

// The two clocks the GPU can stamp into the game's memory (EOP, RELEASE_MEM and COPY_DATA).
// The "GPU clock" counts nanoseconds. The "performance counter" counts the GPU core's clock, the
// one sceGnmGetGpuCoreClockFrequency names: 800 MHz on the console this port presents itself as
// (the game has that number built in and divides by it). The game stamps the start and the end
// of its particle pass and of the whole frame with the performance counter and, when the pass
// seems too long, draws its particles into a picture of half or a quarter of the size; with the
// processor's own counter (several GHz) every pass looked about six times longer than it was.
u64 GpuClock() { return Config::Get().gpu_clock_as_ps4 ? ClockTicks(1'000'000'000) : __rdtsc(); }
u64 GpuPerformanceCounter() { return Config::Get().gpu_clock_as_ps4 ? ClockTicks(800'000'000) : __rdtsc(); }

// What EOP and RELEASE_MEM write, chosen by their 3-bit selector.
void WriteSelected(u32 selector, u64 address, u32 data_low, u32 data_high) {
    switch (selector) {
    case 0:
        break;
    case 1:
        Write32(address, data_low);
        break;
    case 2:
        Write64(address, Address(data_low, data_high));
        break;
    case 3:
        Write64(address, GpuClock());
        break;
    case 4:
        Write64(address, GpuPerformanceCounter());
        break;
    default:
        LOG_WARN(kLog, "end-of-pipe data selector %u is not known", selector);
        break;
    }
}

void Interrupt(u64 ident) {
    GetState().interrupts.fetch_add(1, std::memory_order_relaxed);
    const u32 queues = Kernel::Equeue::Trigger(ident, Kernel::Equeue::kFilterGraphicsCore,
                                               static_cast<s64>(ident));
    LOG_DEBUG(kLog, "interrupt %#llx delivered to %u event queue(s)", ident, queues);
}

// The held-back writes happen now, in their order. The card has to be done with everything
// that writes the game's memory.
// Makes the held-back writes, in their order: all of them (`all`: the card has nothing left to
// write), or those whose batches are known to have run (Renderer::DoneCount).
void RunLate(State& state, bool all = true) {
    const u64 done = all ? ~0ull : Renderer::DoneCount();
    size_t made = 0;
    while (made < state.late.size() && state.late[made].sent <= done) {
        state.late[made].write();
        ++made;
    }
    state.late.erase(state.late.begin(), state.late.begin() + static_cast<std::ptrdiff_t>(made));
}

// gpu_hold_marks: the held end-of-pipe and end-of-shader writes, once the batch with the work
// before them went to the card with the memory that work reads taken. Each then goes the way it
// went at once before this setting: held back until the card is done while what was sent writes
// memory the game can read, or made now. In their order, after the earlier held-back writes.
void ReleaseHeld(State& state) {
    for (State::Late& mark : state.held) {
        if (Renderer::WritesLate()) {
            state.late.push_back(State::Late{mark.address, mark.bytes, Renderer::SentCount(), std::move(mark.write)});
        } else {
            RunLate(state);
            mark.write();
        }
    }
    state.held.clear();
}

struct PendingPresentation {
    u64 ticket = 0;
    Host::Presenter::Target window{};
};

struct Stream {
    bool compute;
    u32 pipe;
    std::vector<PendingPresentation>* presentations = nullptr;
};

void Run(const Stream& stream, const u32* words, u32 count, u32 depth) {
    State& state = GetState();
    const bool census = Census::Enabled();
    const bool geometry = !stream.compute && GeometryView::Enabled();
    const bool render = !stream.compute && Renderer::Enabled();
    const bool compute_render = stream.compute && Renderer::Enabled();
    // gpu_fast_registers: runs of register packets go to the renderer in one call. Nothing in such a
    // run can send a batch or hold a write, so the held-writes check is made once after it.
    const bool fast = render && !census && !geometry && Renderer::FastRegisters();
    u32 i = 0;
    while (i < count) {
        if (fast) {
            const u32 next = Renderer::TakeRegisterPackets(words, count, i);
            if (next != i) {
                i = next;
                if (!state.held.empty() && Renderer::FlushCount() != state.held_flushes) {
                    ReleaseHeld(state);
                }
                continue;
            }
        }
        const u32 header = words[i];
        const u32 type = Pm4::PacketType(header);
        if (type == 2) { // one-word filler
            ++i;
            continue;
        }
        if (type != 3) { // type 0 register write (type 1 does not exist on this GPU)
            i += 1 + (((header >> 16) & 0x3FFFu) + 1);
            continue;
        }
        const u32 body_words = Pm4::BodyWords(header);
        if (i + 1 + body_words > count) {
            LOG_WARN(kLog, "packet %#x at word %u runs past the end of its buffer (%u words)",
                     header, i, count);
            return;
        }
        const u32* body = words + i + 1;
        const u32 op = Pm4::PacketOp(header);
        // A small write of the command stream (a label, an interrupt): the game takes it as "the
        // GPU got this far" and reuses the buffers the draws before it read. Those draws are
        // sent to the card first, with the bytes they read taken. The write then happens at
        // once, unless the card still has to write memory the game can read: then it waits in
        // line until that memory is back, as on the PS4, where the GPU reaches such a write only
        // after running everything before it.
        // gpu_hold_marks: an end-of-pipe or end-of-shader write (`hold`, a fence the game reads)
        // does not cut the batch: it waits until the next batch goes to the card, which takes the
        // memory its draws read before the game can see the write. On the PS4 too the GPU itself
        // can read such a write back only after a wait, so the draws after it see nothing new.
        // Writes of the clocks keep cutting it (their time is the moment of the write).
        const auto visible = [&](u64 address, u64 bytes, std::function<void()> write, const char* what,
                                 bool hold = false) {
            if (render || compute_render) {
                if (hold && Config::Get().gpu_hold_marks && Renderer::HasRecorded()) {
                    if (state.held.empty()) {
                        state.held_flushes = Renderer::FlushCount();
                    }
                    state.held.push_back(State::Late{address, bytes, 0, std::move(write)});
                    return;
                }
                Renderer::OnSubmitEnd(true, what);
                ReleaseHeld(state);
                if (Renderer::WritesLate()) {
                    state.late.push_back(State::Late{address, bytes, Renderer::SentCount(), std::move(write)});
                    return;
                }
                RunLate(state);
            }
            write();
        };
        // A packet that reads or copies the game's memory here, or writes data a later draw may
        // read: the card has to be done with every draw before it, and what the card wrote has
        // to be back in the game's pages.
        const auto settle = [&](const char* what) {
            if (render || compute_render) {
                Renderer::OnSubmitEnd(true, what);
                ReleaseHeld(state);
                Renderer::Settle();
                RunLate(state);
            }
        };
        // The same for a packet whose bytes are known (those it reads here, those it writes here).
        // When the card has nothing left to write there (Renderer::WritesPending) and no write of
        // the stream to them is held back, those bytes of the game's pages are already what the
        // stream so far makes them. Then it is enough to send what was recorded, with the memory as
        // it is now, so that the draws before this packet do not see what it writes; nothing has to
        // be waited for. (Tunnel, 18/11/2026: four copies of 320 to 1408 bytes every frame, from
        // buffers the game fills into tables the particle programs read.)
        const auto settle_for = [&](u64 read_at, u64 read_bytes, u64 write_at, u64 write_bytes, const char* what) {
            if (!render && !compute_render) {
                return;
            }
            const auto open = [&](u64 at, u64 bytes) {
                if (bytes == 0) {
                    return false;
                }
                if (Renderer::WritesPending(at, bytes)) {
                    return true;
                }
                for (const std::vector<State::Late>* list : {&state.late, &state.held}) {
                    for (const State::Late& late : *list) {
                        if (late.address < at + bytes && at < late.address + late.bytes) {
                            return true;
                        }
                    }
                }
                return false;
            };
            if (!Config::Get().gpu_card_copies || open(read_at, read_bytes) || open(write_at, write_bytes)) {
                settle(what);
            } else {
                Renderer::OnSubmitEnd(true, what);
                ReleaseHeld(state);
            }
        };
        if (census) {
            Census::OnPacket(stream.compute, header, body, body_words);
        }
        if (geometry) {
            GeometryView::OnPacket(header, body, body_words);
        }
        if (render) {
            Renderer::OnPacket(header, body, body_words);
        } else if (compute_render) {
            Renderer::OnComputePacket(stream.pipe, header, body, body_words);
        }
        switch (op) {
        case Pm4::kOpNop:
            if (body_words >= 1 && body[0] == Pm4::kMarkFlipPatched) {
                state.flips.fetch_add(1, std::memory_order_relaxed);
                Replay::OnFlip();
                const bool live = !Replay::Playing();
                const bool capped = live && render && stream.presentations != nullptr &&
                                    VideoOut::EffectiveFlipRate().load(std::memory_order_relaxed) != 0;
                if (live && !capped) {
                    VideoOut::FlipReady();
                }
                if (census) {
                    Census::OnFlip();
                }
                if (geometry) {
                    GeometryView::OnFlip();
                }
                if (render) {
                    PendingPresentation* pending = capped ? &stream.presentations->emplace_back() : nullptr;
                    Renderer::OnFlip(pending != nullptr ? &pending->window : nullptr);
                    ReleaseHeld(state); // the frame's last batch went with the flip
                    RunLate(state, !Renderer::WritesLate()); // the frame before this one has run by now
                    if (pending != nullptr) {
                        pending->ticket = VideoOut::FlipReady(true);
                    }
                }
            }
            break;
        case Pm4::kOpWriteData: {
            if (body_words < 4) {
                break;
            }
            const u32 destination = (body[0] >> Pm4::kWriteDataDstShift) & 0xF;
            if (destination != Pm4::kWriteDataDstMemorySync &&
                destination != Pm4::kWriteDataDstMemoryAsync) {
                break; // registers and caches: nothing a game reads back
            }
            const u64 address = Address(body[1] & ~3u, body[2]);
            const bool one_address = (body[0] & Pm4::kWriteDataOneAddress) != 0;
            if (body_words <= 5) { // one or two words: a label
                const u32 first = body[3], second = body_words > 4 ? body[4] : 0;
                const bool two = body_words > 4;
                visible(address, 8, [=] {
                    Write32(address, first);
                    if (two) {
                        Write32(one_address ? address : address + 4, second);
                    }
                }, "WRITE_DATA");
                break;
            }
            // More than a label: data a later draw may read.
            settle_for(0, 0, address, one_address ? 4 : 4ull * (body_words - 3), "WRITE_DATA (data)");
            for (u32 k = 3; k < body_words; ++k) {
                Write32(one_address ? address : address + 4ull * (k - 3), body[k]);
            }
            break;
        }
        case Pm4::kOpEventWriteEop: {
            if (body_words < 5) {
                break;
            }
            const u64 address = Address(body[1] & ~3u, body[2], 0xFFFF);
            const u32 selector = (body[2] >> 29) & 7, low = body[3], high = body[4];
            const bool interrupt = ((body[2] >> 24) & 3) != 0;
            visible(address, 8, [=] {
                WriteSelected(selector, address, low, high);
                if (interrupt) {
                    Interrupt(kInterruptGraphicsEndOfPipe);
                }
            }, "EVENT_WRITE_EOP", selector < 3); // 3 and 4 write a clock: not held
            break;
        }
        case Pm4::kOpEventWriteEos: {
            if (body_words < 4) {
                break;
            }
            if (((body[2] >> 29) & 7) == 2) {
                const u64 address = Address(body[1] & ~3u, body[2], 0xFFFF);
                const u32 value = body[3];
                visible(address, 4, [=] { Write32(address, value); }, "EVENT_WRITE_EOS", true);
            }
            break;
        }
        case Pm4::kOpReleaseMem: {
            if (body_words < 6) {
                break;
            }
            const u64 address = Address(body[2] & ~3u, body[3]);
            const u32 selector = (body[1] >> 29) & 7, low = body[4], high = body[5];
            const bool interrupt = ((body[1] >> 24) & 7) != 0;
            const u64 ident = stream.compute ? kInterruptComputeReleaseMem0 + stream.pipe
                                             : kInterruptGraphicsEndOfPipe;
            visible(address, 8, [=] {
                WriteSelected(selector, address, low, high);
                if (interrupt) {
                    Interrupt(ident);
                }
            }, "RELEASE_MEM", selector < 3); // 3 and 4 write a clock: not held
            break;
        }
        case Pm4::kOpCopyData: {
            if (body_words < 5) {
                break;
            }
            const u32 source = body[0] & 0xF;
            const u32 destination = (body[0] >> 8) & 0xF;
            const bool wide = (body[0] & (1u << 16)) != 0;
            if (destination != 1 && destination != 5) {
                break;
            }
            u64 value = 0;
            if (source == 1) {
                const u64 from = Address(body[1], body[2]);
                if (!Writable(from, 8)) {
                    break;
                }
                settle_for(from, 8, 0, 0, "COPY_DATA"); // the word read may be one the card writes, or a write held back
                std::memcpy(&value, reinterpret_cast<const void*>(from), wide ? 8 : 4);
                TraceCopy("COPY_DATA of a memory word", stream.compute, from, Address(body[3], body[4]), wide ? 8 : 4,
                          static_cast<u32>(value));
            } else if (source == 5) {
                value = Address(body[1], body[2]);
            } else if (source == 9) {
                value = GpuClock();
            } else {
                break; // registers and counters we do not model
            }
            const u64 to = Address(body[3], body[4]);
            visible(to, 8, [=] {
                if (wide) {
                    Write64(to, value);
                } else {
                    Write32(to, static_cast<u32>(value));
                }
            }, "COPY_DATA");
            break;
        }
        case Pm4::kOpDmaData: {
            // A copy or a fill done by the GPU. Each end is the game's memory (0) or the GPU's
            // global store (1); the source can also be a value in the packet (2).
            if (body_words < 6) {
                break;
            }
            const u32 destination = (body[0] >> 20) & 3;
            const u32 source = (body[0] >> 29) & 3;
            const u32 bytes = body[5] & 0x1FFFFF;
            if (destination > 1 || source > 2 || bytes == 0) {
                break; // the remaining forms only warm the GPU's caches
            }
            if ((render || compute_render) && Config::Get().gpu_card_copies) {
                // The card does it where the stream stands: nothing to wait for (Renderer::CopyOnCard).
                // Always when an end is the global store, which the card holds. Between two places
                // of the game's memory only when the card itself still has to write the source (or,
                // for a fill, the destination): the particle systems' counts and lists, a few
                // bytes to a kilobyte each, every frame. Then the bytes do not exist in the game's
                // pages yet, and the other way is to wait for the card. Every other copy stays with
                // the walker, after a wait, as before: textures put together from the game's files
                // when a scene loads, which the texture cache reads from the game's pages, and a
                // copy made by the card reaches those only when its batch has run.
                // Only between places the game has mapped: the card writes the game's own pages too.
                const u64 at_to = Address(body[3], body[4]);
                const u64 at_from = source == 2 ? 0 : Address(body[1], body[2]);
                // gpu_card_fills: a small fill of the game's memory goes to the card too, so it does
                // not cut the batch (tunnel combat, 19/11/2026: 36 fills of 256 bytes a frame, one
                // before each particle system, each cut a batch). The game's pages get the bytes
                // once the batch has run, as on the PS4, where the GPU fills them when it gets there.
                const bool small_fill = source == 2 && destination == 0 && bytes <= kSmallCardFill &&
                                        Config::Get().gpu_card_fills;
                // The same for a small copy between two places of the game's memory (city, 19/11/2026:
                // the particle systems' 4-byte counts copied into a table, about 150 a frame).
                const bool small_copy = source == 0 && destination == 0 && bytes <= kSmallCardFill &&
                                        Config::Get().gpu_card_fills;
                const bool pending = destination == 1 || source == 1 || small_fill || small_copy ||
                                     Renderer::WritesPending(source == 2 ? at_to : at_from, bytes);
                const auto held_over = [&](u64 at, u64 count) {
                    for (const State::Late& mark : state.held) {
                        if (mark.address < at + count && at < mark.address + mark.bytes) {
                            return true;
                        }
                    }
                    return false;
                };
                const bool mapped = pending && (destination == 1 || Writable(at_to, bytes)) &&
                                    (source != 0 || Writable(at_from, bytes)) &&
                                    !(destination == 0 && held_over(at_to, bytes)) &&
                                    !(source == 0 && held_over(at_from, bytes));
                const bool done =
                    !mapped       ? false
                    : source == 2 ? Renderer::FillOnCard(destination == 1, at_to, bytes, body[1])
                                  : Renderer::CopyOnCard(source == 1, at_from, destination == 1, at_to, bytes);
                if (done) {
                    TraceCopy(source == 2 ? "DMA fill, by the card" : "DMA copy, by the card", stream.compute,
                              source == 2 ? 0 : Address(body[1], body[2]), at_to, bytes, source == 2 ? body[1] : 0);
                    state.memory_writes.fetch_add(1, std::memory_order_relaxed);
                    break;
                }
            }
            const u64 store_bytes = 4ull * Gcn::kGlobalStoreWords;
            u8* store = nullptr;
            if (destination == 1 || source == 1) {
                if (!render && !compute_render) {
                    break;
                }
                settle("DMA_DATA");
                store = Renderer::GlobalStore();
                if (store == nullptr) {
                    break;
                }
            }
            u8* to = nullptr;
            if (destination == 1) {
                const u64 at = Address(body[3], body[4]);
                to = at + bytes <= store_bytes ? store + at : nullptr;
            } else {
                const u64 at = Address(body[3], body[4]);
                to = Writable(at, bytes) ? reinterpret_cast<u8*>(at) : nullptr;
            }
            if (to == nullptr) {
                break;
            }
            if (source == 2) {
                if (destination == 0) {
                    settle_for(0, 0, Address(body[3], body[4]), bytes, "DMA_DATA");
                } else {
                    settle("DMA_DATA");
                }
                const u32 value = body[1];
                TraceCopy(destination == 1 ? "DMA fill of the global store" : "DMA fill of memory", stream.compute, 0,
                          Address(body[3], body[4]), bytes, value);
                for (u32 k = 0; k < bytes; ++k) {
                    to[k] = static_cast<u8>(value >> (8 * (k & 3)));
                }
            } else {
                const u64 at = Address(body[1], body[2]);
                const u8* from = source == 1 ? (at + bytes <= store_bytes ? store + at : nullptr)
                                 : Writable(at, bytes) ? reinterpret_cast<const u8*>(at)
                                                       : nullptr;
                if (from == nullptr) {
                    break;
                }
                if (source == 0 && destination == 0) {
                    settle_for(at, bytes, Address(body[3], body[4]), bytes, "DMA_DATA");
                } else {
                    settle("DMA_DATA");
                }
                TraceCopy(source == 1 ? "DMA copy from the global store"
                          : destination == 1 ? "DMA copy into the global store"
                                             : "DMA copy, memory to memory",
                          stream.compute, at, Address(body[3], body[4]), bytes, 0);
                std::memmove(to, from, bytes);
                if (Config::Get().gpu_dma_census && source == 0 && destination == 0) {
                    NoteCopy(at, reinterpret_cast<u64>(to), bytes);
                }
            }
            if (destination == 0 && Renderer::Enabled()) {
                Renderer::NoteWrite(reinterpret_cast<u64>(to), bytes);
            }
            state.memory_writes.fetch_add(1, std::memory_order_relaxed);
            break;
        }
        case Pm4::kOpIndirectBuffer: {
            if (body_words < 3) {
                break;
            }
            const u64 address = Address(body[0] & ~3u, body[1], 0xFFFF);
            const u32 nested_count = body[2] & 0xFFFFF;
            if (depth >= kMaxNesting || !Writable(address, 4ull * nested_count)) {
                LOG_WARN(kLog, "indirect buffer at %#llx (%u words) not followed", address,
                         nested_count);
                break;
            }
            Run(stream, reinterpret_cast<const u32*>(address), nested_count, depth + 1);
            break;
        }
        case Pm4::kOpEventWrite: {
            // The occlusion counters: for each of its depth units the GPU writes how many pixels
            // have passed the depth test so far (64 bits, bit 63 = written), 16 bytes apart. The
            // game zeroes a block, dumps the counters into it before a few draws (headlight glows,
            // light flares) and again 8 bytes further after them, and later reads end - begin on
            // the processor: whether any of it was visible. Without an answer the block stays
            // "not written". The answer is the renderer's count for the draws in between (0 when
            // it does not draw); it is written at once: the game reads it frames later.
            if (body_words < 3 || (body[0] & 0x3F) != Pm4::kEventTypePixelPipeStatDump ||
                ((body[0] >> 8) & 0xF) != Pm4::kEventIndexZpassDone) {
                break; // other events: cache flushes and waits that an instant GPU never needs
            }
            const u64 address = Address(body[1] & ~7u, body[2], 0xFFFF);
            if (!Writable(address, 16ull * Pm4::kZpassCounterPairs)) {
                break;
            }
            constexpr u64 kBase = 0x1000; // the same "so far" at both dumps: only the difference counts
            const u64 count = render ? Renderer::OcclusionDump(address) : 0;
            for (u32 k = 0; k < Pm4::kZpassCounterPairs; ++k) {
                Write64(address + 16ull * k, (kBase + (k == 0 ? count : 0)) | Pm4::kZpassCounterValid);
            }
            state.occlusion_dumps.fetch_add(1, std::memory_order_relaxed);
            break;
        }
        case Pm4::kOpDrawIndex2:
        case Pm4::kOpDrawIndexAuto:
        case Pm4::kOpDrawIndexOffset2:
        case Pm4::kOpDrawIndirect:
        case Pm4::kOpDrawIndexIndirect:
        case Pm4::kOpDrawIndirectMulti:
        case Pm4::kOpDrawIndexIndirectMulti:
        case Pm4::kOpDrawIndexIndirectCountMulti:
            state.draws.fetch_add(1, std::memory_order_relaxed);
            break;
        case Pm4::kOpDispatchDirect:
        case Pm4::kOpDispatchIndirect:
            state.dispatches.fetch_add(1, std::memory_order_relaxed);
            break;
        case Pm4::kOpSetBase:
        case Pm4::kOpClearState:
        case Pm4::kOpIndexBufferSize:
        case Pm4::kOpCondExec:
        case Pm4::kOpIndexBase:
        case Pm4::kOpContextControl:
        case Pm4::kOpIndexType:
        case Pm4::kOpNumInstances:
        case Pm4::kOpMemSemaphore:
        case Pm4::kOpWaitRegMem:
        case Pm4::kOpAcquireMem:
        case Pm4::kOpRewind:
        case Pm4::kOpSetConfigReg:
        case Pm4::kOpSetContextReg:
        case Pm4::kOpSetShReg:
        case Pm4::kOpSetQueueReg:
        case Pm4::kOpSetUconfigReg:
            break; // state for drawing, or waits that an instant GPU never needs
        default:
            if (state.unknown_packets.fetch_add(1, std::memory_order_relaxed) < 32) {
                LOG_INFO(kLog, "packet with operation %#x (%u body words) is not known; skipped",
                         op, body_words);
            }
            break;
        }
        // gpu_hold_marks: a batch went to the card since the first held write (a cut for another
        // reason, the 256-draw pieces, a texture): the work before them went with it.
        if (!state.held.empty() && Renderer::FlushCount() != state.held_flushes) {
            ReleaseHeld(state);
        }
        i += 1 + body_words;
    }
}

// The end of a submission: what is still held goes now, with the batch it waits for, so the game
// sees every write of the command buffers it handed over by the time its call returns.
void ReleaseAtEnd(State& state) {
    if (!state.held.empty()) {
        Renderer::OnSubmitEnd(true, "the end of a submission (held writes)");
        ReleaseHeld(state);
    }
}

} // namespace

void NotePictureRelease(u64 address, u64 bytes) noexcept {
    if (address == 0 || bytes == 0) {
        return;
    }
    try {
        State& state = GetState();
        std::lock_guard guard(state.picture_release_lock);
        state.picture_releases.emplace_back(address, bytes);
        state.picture_release_pending.store(true, std::memory_order_release);
    } catch (...) {
        LOG_WARN(kLog, "forget_freed_pictures: could not queue the release at %#llx (%#llx bytes)", address, bytes);
    }
}

// The reader holds its own lock here. The allocator can publish a release even while an older
// submission is being walked or the reader is waiting for another game thread.
static void ApplyPictureReleases(State& state) {
    if (!state.picture_release_pending.load(std::memory_order_acquire)) {
        return;
    }
    std::vector<std::pair<u64, u64>> releases;
    {
        std::lock_guard guard(state.picture_release_lock);
        releases.swap(state.picture_releases);
        state.picture_release_pending.store(false, std::memory_order_relaxed);
    }
    for (const auto& [address, bytes] : releases) {
        Replay::OnPictureRelease(address, bytes);
        Renderer::ForgetPicturesIn(address, bytes);
    }
}

void SubmitGraphics(const u32* draw_words, u32 draw_count, const u32* constant_words,
                    u32 constant_count) {
    State& state = GetState();
    std::vector<PendingPresentation> presentations;
    std::unique_lock guard(state.lock);
    if (state.graphics_presenting) {
        state.graphics_wake.wait(guard, [&] { return !state.graphics_presenting; });
    }
    ApplyPictureReleases(state);
    {
        Replay::OnGraphics(draw_words, draw_count, constant_words, constant_count);
        const Replay::EventEnd event_end;
        state.graphics_submits.fetch_add(1, std::memory_order_relaxed);
        const bool timed = Renderer::Enabled();
        if (timed) {
            Renderer::OnSubmitTime(true);
        }
        const Stream stream{false, 0, &presentations};
        g_stream_kind.store(0, std::memory_order_relaxed);
        if (timed && draw_words != nullptr && draw_count != 0) {
            Renderer::Foresee(draw_words, draw_count, false, 0);
        }
        // The constant buffer carries data for the draws and is walked first.
        if (constant_words != nullptr && constant_count != 0) {
            Run(stream, constant_words, constant_count, 0);
        }
        if (draw_words != nullptr && draw_count != 0) {
            Run(stream, draw_words, draw_count, 0);
        }
        ReleaseAtEnd(state);
        if (timed) {
            Renderer::OnSubmitEnd();
            Renderer::OnSubmitTime(false);
        }
    }
    if (presentations.empty()) {
        return;
    }
    // Keep graphics and swapchain operations in order. Compute and late delivery can use the
    // walker while VideoOut paces this frame. Reacquire it to serialize the Vulkan queue call.
    state.graphics_presenting = true;
    for (const PendingPresentation& pending : presentations) {
        if (pending.ticket != 0) {
            guard.unlock();
            VideoOut::WaitForPresentation(pending.ticket);
            guard.lock();
        }
        if (pending.window.image != VK_NULL_HANDLE) {
            Renderer::PresentWindow(pending.window);
        }
    }
    state.graphics_presenting = false;
    state.graphics_wake.notify_all();
}

void SubmitCompute(u32 pipe, const u32* words, u32 count) {
    State& state = GetState();
    std::lock_guard guard(state.lock);
    ApplyPictureReleases(state);
    Replay::OnCompute(pipe, words, count);
    const Replay::EventEnd event_end;
    state.compute_submits.fetch_add(1, std::memory_order_relaxed);
    const bool timed = Renderer::Enabled();
    if (timed) {
        Renderer::OnSubmitTime(true, true);
    }
    if (words != nullptr && count != 0) {
        if (timed) {
            Renderer::Foresee(words, count, true, pipe);
        }
        g_stream_kind.store(1 + static_cast<int>(pipe), std::memory_order_relaxed);
        Run(Stream{true, pipe}, words, count, 0);
    }
    ReleaseAtEnd(state);
    if (timed) {
        Renderer::OnSubmitEnd();
        Renderer::OnSubmitTime(false);
    }
}

void CallStarts(bool compute) {
    if (!Renderer::Enabled()) {
        return;
    }
    State& state = GetState();
    std::lock_guard guard(state.lock);
    if (Replay::StartDue()) { // a recording starts here: everything before this call done first
        Renderer::OnSubmitEnd(true, "replay snapshot");
        ReleaseHeld(state);
        Renderer::Settle(true);
        RunLate(state);
        Replay::Start();
    }
    Replay::OnCallStart(compute);
    const Replay::EventEnd event_end;
    Renderer::OnGameCall(compute);
}

// gpu_deliver_late: waits, without the lock, for the card to reach what was sent; then, if nothing
// was sent since, settles (no wait left) and makes the held-back writes, in their order. If
// something was sent meanwhile it waits for that too, so a write is never made before the
// batches that come before it in the stream have run.
void Deliverer() {
    SetThreadDescription(GetCurrentThread(), L"gpu deliverer");
    State& state = GetState();
    std::unique_lock guard(state.lock);
    for (;;) {
        state.deliver_wake.wait(guard, [&] { return state.deliver_due; });
        for (;;) {
            if (!Renderer::WritesLate() && state.late.empty()) {
                break;
            }
            const u64 mark = Renderer::SentMark();
            guard.unlock();
            Renderer::WaitMark(mark);
            guard.lock();
            if (Renderer::SentMark() == mark) {
                Renderer::Settle(true);
                RunLate(state);
                break;
            }
        }
        state.deliver_due = false;
    }
}

void SubmitsDone() {
    State& state = GetState();
    std::lock_guard guard(state.lock);
    if (!Renderer::Enabled()) {
        return;
    }
    Replay::OnSubmitsDone();
    const Replay::EventEnd event_end;
    if ((Renderer::WritesLate() || !state.late.empty()) && Config::Get().gpu_deliver_late &&
        Renderer::SentMark() != 0) {
        if (!state.deliver_started) {
            state.deliver_started = true;
            std::thread(&Deliverer).detach();
        }
        state.deliver_due = true;
        state.deliver_wake.notify_one();
        Renderer::OnCallEnd();
        return;
    }
    if (Renderer::WritesLate() || !state.late.empty()) {
        Renderer::OnSubmitTime(true);
        Renderer::Settle(true);
        RunLate(state);
        Renderer::OnSubmitTime(false);
    }
    Renderer::OnCallEnd();
}

namespace {
void LogReport() {
    const Counters c = GetCounters();
    LOG_INFO(kLog, "command reader: %llu graphics submits, %llu compute submits, %llu draws and "
                   "%llu dispatches %s, %llu memory writes, %llu interrupts, %llu flips, "
                   "%llu packets of unknown kind",
             c.graphics_submits, c.compute_submits, c.draws, c.dispatches,
             Renderer::Enabled() ? "seen" : "skipped (no --gpu_view)", c.memory_writes, c.interrupts, c.flips,
             c.unknown_packets);
    LOG_INFO(kLog, "occlusion counter dumps answered: %llu", GetState().occlusion_dumps.load());
}
const int g_report_registered = (Runtime::AddShutdownReport(&LogReport), 0);

// When the pictures stop (Runtime::WatchProgress): the writes of the command stream still held.
void LogStall() {
    State& state = GetState();
    if (!state.lock.try_lock()) {
        LOG_WARN(kLog, "stall: the walker's lock is taken (a stream is being walked, or a write is being delivered)");
        return;
    }
    LOG_WARN(kLog, "stall: %zu writes of the command stream held back for the card (the first waits for batch %llu; "
                   "%llu done), %zu end-of-pipe writes held for the next batch; deliverer %s, due %s",
             state.late.size(), state.late.empty() ? 0ull : state.late.front().sent, Renderer::DoneCount(),
             state.held.size(), state.deliver_started ? "started" : "not started", state.deliver_due ? "yes" : "no");
    state.lock.unlock();
}
const int g_stall_registered = (Runtime::AddStallReport(&LogStall), 0);
} // namespace

Counters GetCounters() {
    const State& state = GetState();
    return Counters{state.graphics_submits.load(), state.compute_submits.load(),
                    state.draws.load(),            state.dispatches.load(),
                    state.memory_writes.load(),    state.interrupts.load(),
                    state.flips.load(),            state.unknown_packets.load()};
}

} // namespace Gpu
