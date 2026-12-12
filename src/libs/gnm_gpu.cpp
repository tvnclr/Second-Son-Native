// SPDX-License-Identifier: GPL-3.0-or-later
#include "libs/gnm_gpu.h"

#include <algorithm>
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
#include "kernel/memory.h"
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
    // The writes of the stream that tell the game "the GPU got this far" (`visible` in Run): how many
    // were asked for (under the lock) and how many were made. sceGnmSubmitDone waits on these with
    // gpu_reader_thread (GameSubmitDone).
    u64 marks_queued = 0;
    std::atomic<u64> marks_made{0};
    std::atomic<u32> marks_waiters{0};
    // gpu_reader_compute_first: the deliverer is about to take the lock; the reader lets it, between
    // two notes, instead of taking it again at once.
    std::atomic<bool> deliverer_waiting{false};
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

// One write of the stream the game takes as "the GPU got this far" was made (marks_made).
void NoteMarkMade(State& state) {
    state.marks_made.fetch_add(1, std::memory_order_seq_cst);
    if (state.marks_waiters.load(std::memory_order_seq_cst) != 0) {
        state.marks_made.notify_all();
    }
}

// The held-back writes happen now, in their order. The card has to be done with everything
// that writes the game's memory.
// Makes the held-back writes, in their order: all of them (`all`: the card has nothing left to
// write), or those whose batches are known to have run (Renderer::DoneCount).
// RunLateUpTo: those held back when no more than `done` batches had been sent.
void RunLateUpTo(State& state, u64 done) {
    size_t made = 0;
    while (made < state.late.size() && state.late[made].sent <= done) {
        state.late[made].write();
        NoteMarkMade(state);
        ++made;
    }
    state.late.erase(state.late.begin(), state.late.begin() + static_cast<std::ptrdiff_t>(made));
}

void RunLate(State& state, bool all = true) {
    RunLateUpTo(state, all ? ~0ull : Renderer::DoneCount());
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
            NoteMarkMade(state);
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
            ++state.marks_queued;
            if (stream.compute && RingTimelineOn()) {
                NoteRingEvent(RingEvent::kLabelQueued);
                write = [inner = std::move(write)] {
                    inner();
                    NoteRingEvent(RingEvent::kLabelWritten);
                };
            }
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
            NoteMarkMade(state);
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
                Renderer::SettleStore(); // the card may still count in the store (ds_append)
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

// The walk of a submission, a compute stretch, a call's start and end: on the game's thread, or on
// the command reader thread with gpu_reader_thread (the public functions below).
static void SubmitGraphicsNow(const u32* draw_words, u32 draw_count, const u32* constant_words,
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

static void SubmitComputeNow(u32 pipe, const u32* words, u32 count) {
    State& state = GetState();
    std::lock_guard guard(state.lock);
    NoteRingEvent(RingEvent::kWalkStart);
    struct WalkEnd {
        ~WalkEnd() { NoteRingEvent(RingEvent::kWalkEnd); }
    } walk_end;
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

static bool ReaderOn();

static void CallStartsNow(bool compute) {
    if (!Renderer::Enabled()) {
        return;
    }
    State& state = GetState();
    std::lock_guard guard(state.lock);
    if (ReaderOn()) {
        // gpu_reader_thread: a recording would keep the game's pages as they are when the reader gets
        // here, which may already be the next frame's: it is refused.
        static bool refused = false;
        if (!refused && Replay::StartDue()) {
            refused = true;
            LOG_WARN(kLog, "replay: no recording with gpu_reader_thread=1 (the reader walks behind the game, so the "
                           "pages it would keep are not the ones of the recorded calls)");
        }
    } else if (Replay::StartDue()) { // a recording starts here: everything before this call done first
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
// gpu_reader_compute_first or gpu_compute_queue: the reader can send more batches while a compute
// doorbell's writes wait here, so "nothing was sent since" may not come before the frame's end.
// Then the writes held back for the batches the card has reached are made at once (each batch
// brings its compute writes back to the game's pages itself: Renderer::WritesBackByBatch), and the
// reader is asked to leave the lock between two notes.
void Deliverer() {
    SetThreadDescription(GetCurrentThread(), L"gpu deliverer");
    static const bool compute_first = Config::Get().gpu_reader_compute_first;
    State& state = GetState();
    std::unique_lock guard(state.lock);
    for (;;) {
        state.deliver_wake.wait(guard, [&] { return state.deliver_due; });
        for (;;) {
            if (!Renderer::WritesLate() && state.late.empty()) {
                break;
            }
            static const bool deliver_by_batch = Config::Get().gpu_deliver_by_batch;
            const bool dedicated = Renderer::ComputeQueueActive() || deliver_by_batch;
            const bool by_batch = compute_first || dedicated;
            u64 mark = Renderer::SentMark();
            if (dedicated && !state.late.empty() && Renderer::WritesBackByBatch()) {
                // Wait for the oldest pending label's batch, even if more work has been sent.
                mark = std::min(mark, state.late.front().sent);
            }
            guard.unlock();
            const bool reached = Renderer::WaitMark(mark);
            NoteRingEvent(RingEvent::kDelivererWoke);
            if (by_batch) {
                state.deliverer_waiting.store(true, std::memory_order_seq_cst);
            }
            guard.lock();
            NoteRingEvent(RingEvent::kDelivererLocked);
            state.deliverer_waiting.store(false, std::memory_order_relaxed);
            if (!reached) {
                break;
            }
            if (Renderer::SentMark() == mark) {
                Renderer::Settle(true);
                RunLate(state);
                break;
            }
            if (by_batch && mark != 0 && Renderer::WritesBackByBatch()) {
                RunLateUpTo(state, mark);
                if (state.late.empty()) {
                    break; // the rest is the reader's (ReleasePrevious, Settle) or the next call end's
                }
            }
        }
        state.deliver_due = false;
    }
}

static void SubmitsDoneNow() {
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

// ---- gpu_reader_thread: the walker on a thread of its own, beside the game ----
// What the game asks: its submissions (sceGnmSubmit[AndFlip]CommandBuffers) and compute doorbells
// (sceGnmDingDong) hand over command words that stay in its memory; on the PS4 the call returns at
// once and the GPU reads them later. The game reuses them only after it saw a label the stream
// writes after them (SubmitFrame 0x1f1e30 polls the previous frame's end-of-pipe label at
// eboot+0x1f2716 before it submits and switches its five pairs of halves; a compute ring's words
// after its read pointer passed them). Here every one of those labels is written by the walker or by
// the gpu deliverer, after the walker walked the packets before it (and after the card ran them
// when it still had to write memory the game reads), so the words can be read in place.
// What this does: each call of the game leaves notes (call start, graphics pair, compute stretch,
// call end, the ring's read pointer) in one queue, in its order, and the "command reader" thread
// walks them with the same functions as before. The game waits only where it polls by itself:
// labels and flips as written by the reader and the deliverer, and sceGnmSubmitDone, which lets it
// be at most one SubmitDone ahead of the reader (GameSubmitDone). Everything the walker owns is
// then touched by the reader and the deliverer only, under the reader's lock as before.
namespace {

s64 Ticks() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}

bool OverlapOn() {
    static const bool on = Config::Get().gpu_overlap_log;
    return on;
}

// gpu_overlap_log: QueryPerformanceCounter ticks, summed between two log lines.
struct Overlap {
    std::atomic<u64> waits[static_cast<u32>(GameWait::kCount)]{};
    std::atomic<u64> call_ticks{0};   // the game's threads inside the calls of this file
    std::atomic<u64> reader_ticks{0}; // the command reader thread walking notes
    std::atomic<bool> particle_timed{false};
    std::mutex lock; // the rest: GameFlipSubmitted (the game's thread)
    s64 last_flip = 0, window_start = 0;
    u64 frame_ticks = 0, game_flips = 0, behind_sum = 0, behind_max = 0;
    u32 frames = 0;
};

Overlap& GetOverlap() {
    static Overlap* overlap = new Overlap;
    return *overlap;
}

// The time a game's thread spends in one of the calls below (leaving notes, or walking).
struct CallTimer {
    s64 begin = OverlapOn() ? Ticks() : 0;
    CallTimer() = default;
    CallTimer(const CallTimer&) = delete;
    CallTimer& operator=(const CallTimer&) = delete;
    ~CallTimer() {
        if (begin != 0) {
            GetOverlap().call_ticks.fetch_add(static_cast<u64>(Ticks() - begin), std::memory_order_relaxed);
        }
    }
};

struct ReaderNote {
    enum Kind : u8 { kCallStarts, kGraphics, kCompute, kCallEnds, kReadPointer, kSubmitDone } kind;
    bool compute = false;          // kCallStarts
    u32 pipe = 0;                  // kCompute
    const u32* words = nullptr;    // kGraphics: the draw buffer; kCompute: the stretch of the ring
    u32 count = 0;                 // their words; kReadPointer: the value
    const u32* constants = nullptr; // kGraphics
    u32 constant_count = 0;
    u32* pointer = nullptr;        // kReadPointer
    u32 thread = 0;                // the game's thread that left it (a call's notes are that thread's)
};

struct Reader {
    std::mutex lock;
    std::condition_variable wake;   // the reader: a note was left
    std::condition_variable passed; // GameSubmitDone: the reader passed a kSubmitDone note
    std::deque<ReaderNote> notes;
    bool started = false;
    u64 left = 0, walked = 0;       // notes in all (shutdown report, stall report)
    u64 done_left = 0, done_passed = 0;
    u64 done_queued[4]{};           // State::marks_queued when the reader passed kSubmitDone n (index n & 3)
    bool in_compute = false;        // the reader took a compute call's start and not yet its read pointer
    u32 compute_thread = 0;         // ... of this thread
    const u32* kept_words = nullptr; // gpu_reader_compute_first: the call last kept in its place by a wait
    u64 kept_made = 0;               // State::marks_made then
    u32 kept_turns = 0;              // notes taken since it was looked through
};

Reader& GetReader() {
    static Reader* reader = new Reader;
    return *reader;
}

// ---- gpu_reader_compute_first ----
// On the PS4 a compute queue's ring runs beside the graphics ring: compute work the game rings for
// while the GPU is still busy with an earlier frame's draws starts without waiting for them. The
// only orders the game can count on between the two are a WAIT_REG_MEM in one stream on a word the
// other writes, or its own processor waiting for a label before it rings. Both hold here when a
// compute call's notes are taken ahead of graphics notes still in the queue:
//   - a label the game waited for was written after the reader walked everything before it, so the
//     graphics the compute call can depend on that way were walked (and sent) already;
//   - the call's words (and the indirect buffers they name) are looked through first: if a
//     WAIT_REG_MEM on a memory word is not met now (a label of graphics not walked yet, a label held
//     for the card, a mark another thread of the game has not written), the call keeps its place,
//     and so does every compute call after it.
// "Ahead" is between two notes: a graphics call hands over about 70 command buffers a frame, so
// the next point is a fraction of a millisecond away, and between two pairs the walker is where it
// is between two game calls (the registers stay; compute keeps its own). Never past a
// sceGnmSubmitDone note (its count of the writes asked for stays the one of the game's order).
constexpr u32 kMostScannedWords = 1u << 20; // a compute call this long is left in its place

bool ComputeFirst() {
    static const bool on = Config::Get().gpu_reader_compute_first;
    return on;
}

std::atomic<u64> g_compute_ahead{0}, g_compute_kept{0}, g_compute_waits{0}; // for the overlap line

// The walk of one compute call looked through ahead of time: the words it looked at, and the words
// its own packets write before a later packet (RELEASE_MEM, EVENT_WRITE_EOS, WRITE_DATA), so that a
// WAIT_REG_MEM on a label the same call writes just before it (the usual fence-and-wait pair) counts
// as met, as it is when the walker gets there.
struct WaitScan {
    u32 budget = kMostScannedWords;
    std::vector<std::pair<u64, u32>> written; // address of a 32-bit word, its value; later ones win
    void Write(u64 address, u32 value) {
        for (auto& [at, word] : written) {
            if (at == address) {
                word = value;
                return;
            }
        }
        written.emplace_back(address, value);
    }
};

// Whether every WAIT_REG_MEM on a memory word in these words (and the indirect buffers they name)
// is met now, or by what the words before it write.
bool WaitsMet(const u32* words, u32 count, u32 depth, WaitScan& scan) {
    u32 i = 0;
    while (i < count) {
        if (scan.budget == 0) {
            return false;
        }
        --scan.budget;
        const u32 header = words[i];
        const u32 type = Pm4::PacketType(header);
        if (type == 2) {
            ++i;
            continue;
        }
        if (type != 3) {
            i += 1 + (((header >> 16) & 0x3FFFu) + 1);
            continue;
        }
        const u32 body_words = Pm4::BodyWords(header);
        if (i + 1 + body_words > count) {
            return true; // the walk stops here too
        }
        const u32* body = words + i + 1;
        const u32 op = Pm4::PacketOp(header);
        if (op == Pm4::kOpWaitRegMem && body_words >= 5 && (body[0] & Pm4::kWaitMemory) != 0) {
            g_compute_waits.fetch_add(1, std::memory_order_relaxed);
            const u64 address = ((static_cast<u64>(body[2]) << 32) | body[1]) & ~3ull;
            u32 word = 0;
            bool known = false;
            for (const auto& [at, value] : scan.written) {
                if (at == address) {
                    word = value;
                    known = true;
                }
            }
            if (!known) {
                Kernel::Memory::Mapping mapping;
                if (!Kernel::Memory::Find(address, &mapping) || mapping.reserved_only ||
                    address + 4 > mapping.address + mapping.size) {
                    return false;
                }
                word = *reinterpret_cast<const volatile u32*>(address);
            }
            word &= body[4];
            const u32 wanted = body[3], compare = body[0] & 7;
            const bool met = compare == 0   ? true
                             : compare == 1 ? word < wanted
                             : compare == 2 ? word <= wanted
                             : compare == 3 ? word == wanted
                             : compare == 4 ? word != wanted
                             : compare == 5 ? word >= wanted
                             : compare == 6 ? word > wanted
                                            : true;
            if (!met) {
                return false;
            }
        } else if (op == Pm4::kOpReleaseMem && body_words >= 6) {
            const u64 address = Address(body[2] & ~3u, body[3]);
            const u32 selector = (body[1] >> 29) & 7;
            if (selector == 1 || selector == 2) {
                scan.Write(address, body[4]);
                if (selector == 2) {
                    scan.Write(address + 4, body[5]);
                }
            } else if (selector != 0) {
                return false; // a clock: its value is not known ahead
            }
        } else if (op == Pm4::kOpEventWriteEos && body_words >= 4 && ((body[2] >> 29) & 7) == 2) {
            scan.Write(Address(body[1] & ~3u, body[2], 0xFFFF), body[3]);
        } else if (op == Pm4::kOpWriteData && body_words >= 4) {
            const u32 destination = (body[0] >> Pm4::kWriteDataDstShift) & 0xF;
            if (destination == Pm4::kWriteDataDstMemorySync || destination == Pm4::kWriteDataDstMemoryAsync) {
                const u64 address = Address(body[1] & ~3u, body[2]);
                const bool one_address = (body[0] & Pm4::kWriteDataOneAddress) != 0;
                for (u32 k = 3; k < body_words && k < 3 + 64; ++k) {
                    scan.Write(one_address ? address : address + 4ull * (k - 3), body[k]);
                }
            }
        } else if (op == Pm4::kOpIndirectBuffer && body_words >= 3) {
            const u64 address = Address(body[0] & ~3u, body[1], 0xFFFF);
            const u32 nested = body[2] & 0xFFFFF;
            if (depth < kMaxNesting && Writable(address, 4ull * nested) &&
                !WaitsMet(reinterpret_cast<const u32*>(address), nested, depth + 1, scan)) {
                return false;
            }
        }
        i += 1 + body_words;
    }
    return true;
}

// Under the reader's lock: puts the first whole compute call of the queue at its front when graphics
// notes are before it and it may go first (see above).
void TakeComputeAhead(Reader& r) {
    std::deque<ReaderNote>& notes = r.notes;
    if (r.in_compute || notes.empty() || (notes.front().kind == ReaderNote::kCallStarts && notes.front().compute)) {
        return; // the reader is inside a compute call, or one is first already
    }
    size_t start = 0;
    for (size_t i = 0; i < notes.size(); ++i) {
        if (notes[i].kind == ReaderNote::kSubmitDone) {
            return;
        }
        if (notes[i].kind == ReaderNote::kCallStarts && notes[i].compute) {
            start = i;
            break;
        }
    }
    if (start == 0) {
        return; // none, or it is first already
    }
    const u32 thread = notes[start].thread;
    std::vector<size_t> call{start};
    bool whole = false;
    const u32* first_words = nullptr;
    for (size_t i = start + 1; i < notes.size() && !whole; ++i) {
        const ReaderNote& note = notes[i];
        if (note.kind == ReaderNote::kSubmitDone) {
            return; // another thread's sceGnmSubmitDone inside the call: keep the order
        }
        if (note.thread != thread) {
            continue;
        }
        if (note.kind == ReaderNote::kCompute) {
            first_words = first_words != nullptr ? first_words : note.words;
        } else if (note.kind == ReaderNote::kReadPointer) {
            whole = true;
        } else if (note.kind != ReaderNote::kCallEnds) {
            return; // not a doorbell's notes as gnm.cpp leaves them: keep the order
        }
        call.push_back(i);
    }
    if (!whole) {
        return; // the game is still leaving them: the next note's turn looks again
    }
    // A call kept in its place is looked through again only once a write the stream asked for was
    // made since (the word it waits for may be one of them), or every 16th note (a word another
    // thread of the game writes): looking through ~70 times a frame would hold this lock too long.
    const u64 made = GetState().marks_made.load(std::memory_order_relaxed);
    if (first_words == r.kept_words && made == r.kept_made && ++r.kept_turns < 16) {
        return;
    }
    WaitScan scan;
    bool met = true;
    for (const size_t i : call) {
        if (notes[i].kind == ReaderNote::kCompute) {
            met = met && WaitsMet(notes[i].words, notes[i].count, 0, scan);
        }
    }
    if (!met) {
        r.kept_words = first_words;
        r.kept_made = made;
        r.kept_turns = 0;
        g_compute_kept.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    r.kept_words = nullptr;
    std::deque<ReaderNote> reordered;
    size_t next = 0;
    for (const size_t i : call) {
        reordered.push_back(notes[i]);
    }
    for (size_t i = 0; i < notes.size(); ++i) {
        if (next < call.size() && call[next] == i) {
            ++next;
            continue;
        }
        reordered.push_back(notes[i]);
    }
    notes.swap(reordered);
    g_compute_ahead.fetch_add(1, std::memory_order_relaxed);
}

void ReaderThread() {
    SetThreadDescription(GetCurrentThread(), L"command reader");
    Reader& r = GetReader();
    State& state = GetState();
    for (;;) {
        ReaderNote note;
        {
            std::unique_lock guard(r.lock);
            r.wake.wait(guard, [&r] { return !r.notes.empty(); });
            if (ComputeFirst()) {
                TakeComputeAhead(r);
            }
            note = r.notes.front();
            r.notes.pop_front();
            if (note.kind == ReaderNote::kCallStarts && note.compute) {
                r.in_compute = true;
                r.compute_thread = note.thread;
            } else if (note.kind == ReaderNote::kReadPointer && note.thread == r.compute_thread) {
                r.in_compute = false;
            }
        }
        if (ComputeFirst()) {
            // The deliverer waits for the lock to make writes the game waits for: it goes first.
            while (state.deliverer_waiting.load(std::memory_order_seq_cst)) {
                std::this_thread::yield();
            }
        }
        const s64 begin = OverlapOn() ? Ticks() : 0;
        switch (note.kind) {
        case ReaderNote::kCallStarts:
            CallStartsNow(note.compute);
            break;
        case ReaderNote::kGraphics:
            SubmitGraphicsNow(note.words, note.count, note.constants, note.constant_count);
            break;
        case ReaderNote::kCompute:
            SubmitComputeNow(note.pipe, note.words, note.count);
            break;
        case ReaderNote::kCallEnds:
            SubmitsDoneNow();
            break;
        case ReaderNote::kReadPointer: // everything up to here has been walked: the game may reuse it
            *reinterpret_cast<volatile u32*>(note.pointer) = note.count;
            break;
        case ReaderNote::kSubmitDone: {
            u64 queued = 0;
            {
                std::lock_guard guard(state.lock);
                queued = state.marks_queued;
            }
            {
                std::lock_guard guard(r.lock);
                r.done_queued[(r.done_passed + 1) & 3] = queued;
                ++r.done_passed;
            }
            r.passed.notify_all();
            break;
        }
        }
        if (begin != 0) {
            GetOverlap().reader_ticks.fetch_add(static_cast<u64>(Ticks() - begin), std::memory_order_relaxed);
        }
        std::lock_guard guard(r.lock);
        ++r.walked;
    }
}

// Under the reader's lock.
void LeaveNoteLocked(Reader& r, const ReaderNote& note) {
    if (!r.started) {
        r.started = true;
        std::thread(&ReaderThread).detach();
    }
    r.notes.push_back(note);
    ++r.left;
    r.wake.notify_one();
}

void LeaveNote(ReaderNote note) {
    note.thread = GetCurrentThreadId();
    Reader& r = GetReader();
    std::lock_guard guard(r.lock);
    LeaveNoteLocked(r, note);
}

// When the pictures stop (Runtime::WatchProgress): how far behind the game the reader is.
void LogReaderStall() {
    Reader& r = GetReader();
    std::lock_guard guard(r.lock);
    if (!r.started) { // no reader thread (and ReaderOn is not asked here: it may start the renderer)
        return;
    }
    LOG_WARN(kLog, "stall: the command reader has %zu notes to walk (%llu left, %llu walked); sceGnmSubmitDone %llu "
                   "left, %llu passed; writes the stream asked for %llu made",
             r.notes.size(), r.left, r.walked, r.done_left, r.done_passed, GetState().marks_made.load());
}
const int g_reader_stall_registered = (Runtime::AddStallReport(&LogReaderStall), 0);

} // namespace

static bool ReaderOn() {
    static const bool on = [] {
        const Config::Settings& c = Config::Get();
        if (!c.gpu_reader_thread || !Renderer::Enabled()) {
            return false;
        }
        if (!c.replay.empty()) {
            LOG_INFO(kLog, "gpu_reader_thread: off while a replay plays (the player writes each call's pages just "
                           "before the call)");
            return false;
        }
        LOG_INFO(kLog, "gpu_reader_thread: the game's submissions and compute doorbells are walked by the command "
                       "reader thread; the game waits only at its own polls and at sceGnmSubmitDone");
        return true;
    }();
    return on;
}

void SubmitGraphics(const u32* draw_words, u32 draw_count, const u32* constant_words, u32 constant_count) {
    const CallTimer timer;
    if (!ReaderOn()) {
        SubmitGraphicsNow(draw_words, draw_count, constant_words, constant_count);
        return;
    }
    ReaderNote note{ReaderNote::kGraphics};
    note.words = draw_words;
    note.count = draw_count;
    note.constants = constant_words;
    note.constant_count = constant_count;
    LeaveNote(note);
}

void SubmitCompute(u32 pipe, const u32* words, u32 count) {
    const CallTimer timer;
    NoteRingEvent(RingEvent::kDoorbell);
    if (!ReaderOn()) {
        SubmitComputeNow(pipe, words, count);
        return;
    }
    ReaderNote note{ReaderNote::kCompute};
    note.pipe = pipe;
    note.words = words;
    note.count = count;
    LeaveNote(note);
}

void CallStarts(bool compute) {
    const CallTimer timer;
    if (!ReaderOn()) {
        CallStartsNow(compute);
        return;
    }
    ReaderNote note{ReaderNote::kCallStarts};
    note.compute = compute;
    LeaveNote(note);
}

void SubmitsDone() {
    const CallTimer timer;
    if (!ReaderOn()) {
        SubmitsDoneNow();
        return;
    }
    LeaveNote(ReaderNote{ReaderNote::kCallEnds});
}

void ReadPointerAfter(u32* pointer, u32 value) {
    if (!ReaderOn()) {
        *pointer = value; // everything up to here has been walked
        return;
    }
    ReaderNote note{ReaderNote::kReadPointer};
    note.pointer = pointer;
    note.count = value;
    LeaveNote(note);
}

// The game is never more than one sceGnmSubmitDone ahead of the reader, and never sees this call
// return before every write the stream asked for before the previous one was made (labels the
// game polls, held for the card by the deliverer). Other ports that let the game go on before the
// deferred labels were written got heap corruption after minutes (local\handoff\research\
// ports-2026-12\06-reader-off-the-game-thread.md, summary item 8). In a steady frame the game has
// already waited for all of it (wait B, the label at +0x1f2716), so this should cost nothing.
void GameSubmitDone() {
    if (!Config::Get().gpu_reader_thread) {
        return;
    }
    const s64 begin = OverlapOn() ? Ticks() : 0;
    Reader& r = GetReader();
    u64 target = 0;
    {
        std::unique_lock guard(r.lock);
        if (!r.started) {
            // No note left yet: the reader is off, or no submission came. ReaderOn is not asked here,
            // as its first question starts the renderer, which only a submission should do.
            return;
        }
        const u64 number = ++r.done_left;
        LeaveNoteLocked(r, ReaderNote{ReaderNote::kSubmitDone});
        if (number > 1) {
            r.passed.wait(guard, [&] { return r.done_passed >= number - 1; });
            target = r.done_queued[(number - 1) & 3];
        }
    }
    State& state = GetState();
    if (state.marks_made.load(std::memory_order_seq_cst) < target) {
        state.marks_waiters.fetch_add(1, std::memory_order_seq_cst);
        for (u64 seen = state.marks_made.load(std::memory_order_seq_cst); seen < target;
             seen = state.marks_made.load(std::memory_order_seq_cst)) {
            state.marks_made.wait(seen, std::memory_order_seq_cst);
        }
        state.marks_waiters.fetch_sub(1, std::memory_order_seq_cst);
    }
    if (begin != 0) {
        NoteGameWait(GameWait::kSubmitDone, static_cast<u64>(Ticks() - begin));
    }
}

namespace {
struct RingTimeline {
    std::atomic<s64> last[static_cast<u32>(RingEvent::kCount)]{};
    std::mutex card_lock; // the card's records (the thread that reads the batches' times)
    std::deque<RingCardBatch> card;
    std::vector<std::pair<s64, s64>> wait_spans; // the main thread: this window's waits A
    // The game's main thread only (wait A):
    std::vector<double> waits, inside[static_cast<u32>(RingEvent::kCount)];
    u32 before[static_cast<u32>(RingEvent::kCount)]{}, never[static_cast<u32>(RingEvent::kCount)]{};
    s64 window_start = 0;
    u32 rows = 0;
};

RingTimeline& GetRingTimeline() {
    static RingTimeline* timeline = new RingTimeline;
    return *timeline;
}

double Quantile(std::vector<double>& values, double q) {
    if (values.empty()) {
        return 0;
    }
    const size_t at = std::min(values.size() - 1, static_cast<size_t>(q * static_cast<double>(values.size())));
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(at), values.end());
    return values[at];
}
} // namespace

int StreamKind() {
    return g_stream_kind.load(std::memory_order_relaxed);
}

bool RingTimelineOn() {
    static const bool on = Config::Get().particle_timeline;
    return on;
}

void NoteRingCard(const RingCardBatch& batch) {
    if (!RingTimelineOn()) {
        return;
    }
    RingTimeline& t = GetRingTimeline();
    std::lock_guard guard(t.card_lock);
    t.card.push_back(batch);
    while (t.card.size() > 8192) {
        t.card.pop_front();
    }
}

void NoteRingEvent(RingEvent event) {
    if (RingTimelineOn()) {
        GetRingTimeline().last[static_cast<u32>(event)].store(Ticks(), std::memory_order_relaxed);
    }
}

void RingTimelineWait(s64 begin, s64 end) {
    if (!RingTimelineOn()) {
        return;
    }
    static const char* const kNames[] = {"doorbell",  "walk start", "walk end",       "label queued", "handed",
                                         "submitted", "deliverer woke", "deliverer locked", "label written"};
    constexpr u32 kEvents = static_cast<u32>(RingEvent::kCount);
    RingTimeline& t = GetRingTimeline();
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    const double per_ms = static_cast<double>(frequency.QuadPart) / 1000.0;
    const double wait = static_cast<double>(end - begin) / per_ms;
    t.waits.push_back(wait);
    t.wait_spans.push_back({begin, end});
    char row[512];
    int used = std::snprintf(row, sizeof(row), "ring timeline row %u: wait A %.3f ms; last", t.rows, wait);
    for (u32 e = 0; e < kEvents; ++e) {
        const s64 at = t.last[e].load(std::memory_order_relaxed);
        if (at == 0) {
            ++t.never[e];
            continue;
        }
        const double offset = static_cast<double>(at - begin) / per_ms; // > 0: inside the wait
        if (at > begin && at <= end) {
            t.inside[e].push_back(offset);
        } else if (at <= begin) {
            ++t.before[e];
        }
        if (used > 0 && used < static_cast<int>(sizeof(row))) {
            used += std::snprintf(row + used, sizeof(row) - static_cast<size_t>(used), " %s %+.3f", kNames[e], offset);
        }
    }
    if (t.rows < 400) { // a few hundred rows of the run's start, for reading one by one
        LOG_INFO("gpu.ring", "%s", row);
    }
    ++t.rows;
    const s64 now = Ticks();
    if (t.window_start == 0) {
        t.window_start = now;
    }
    if (static_cast<double>(now - t.window_start) / per_ms < 10000.0) {
        return;
    }
    const double waits = static_cast<double>(t.waits.size());
    std::string line;
    char text[200];
    std::snprintf(text, sizeof(text), "ring timeline, %zu waits A: median %.3f ms, p90 %.3f;", t.waits.size(),
                  Quantile(t.waits, 0.5), Quantile(t.waits, 0.9));
    line += text;
    for (u32 e = 0; e < kEvents; ++e) {
        std::snprintf(text, sizeof(text), " %s: inside %.0f%% (at median %.3f, p90 %.3f ms), before %.0f%%;",
                      kNames[e], 100.0 * static_cast<double>(t.inside[e].size()) / waits,
                      Quantile(t.inside[e], 0.5), Quantile(t.inside[e], 0.9),
                      100.0 * static_cast<double>(t.before[e]) / waits);
        line += text;
        t.inside[e].clear();
        t.before[e] = t.never[e] = 0;
    }
    LOG_INFO("gpu.ring", "%s", line.c_str());
    // The card's side (gpu_times + calibrated clocks): for each wait, the ring batch that ended last
    // before the wait did. Its start against the wait's start: > 0, the card had not begun it when
    // the game began to wait (work ahead of it on the card).
    {
        std::vector<double> start_after, ring_own, after_ring, wake, ring_start_after;
        std::vector<double> ahead_slow, ahead_quick, older_slow, older_quick, held_slow, held_quick;
        u32 matched = 0, unmatched = 0;
        std::lock_guard guard(t.card_lock);
        for (const auto& [w_begin, w_end] : t.wait_spans) {
            const RingCardBatch* best = nullptr;
            for (const RingCardBatch& b : t.card) {
                if (b.batch_end <= w_end && b.batch_end > w_begin - static_cast<s64>(20.0 * per_ms) &&
                    (best == nullptr || b.batch_end > best->batch_end)) {
                    best = &b;
                }
            }
            if (best == nullptr) {
                ++unmatched;
                continue;
            }
            ++matched;
            start_after.push_back(static_cast<double>(best->batch_start - w_begin) / per_ms);
            ring_start_after.push_back(static_cast<double>(best->ring_start - w_begin) / per_ms);
            ring_own.push_back(best->ring_ms);
            after_ring.push_back(static_cast<double>(best->batch_end - best->ring_end) / per_ms);
            wake.push_back(static_cast<double>(w_end - best->batch_end) / per_ms);
            // What a ring batch waited behind (the judge on eb7ee47): the batches on their way ahead of it when
            // it was sent, in the waits where it began on the card over 2 ms after the game began to wait, and
            // in the others.
            const bool slow = static_cast<double>(best->batch_start - w_begin) / per_ms > 2.0;
            (slow ? ahead_slow : ahead_quick).push_back(best->ahead);
            (slow ? older_slow : older_quick).push_back(best->ahead_older);
            (slow ? held_slow : held_quick).push_back(best->ahead_held);
        }
        LOG_INFO("gpu.ring", "ring timeline, what the ring batch waited behind: %zu slow waits (began on the card over 2 ms "
                              "after the wait): batches ahead of it when sent median %.0f (p90 %.0f), of them sent in an earlier "
                              "frame median %.0f (p90 %.0f), still in the port's sender median %.0f (p90 %.0f); %zu other waits: ahead "
                              "median %.0f, earlier frame median %.0f, in the sender median %.0f",
                 ahead_slow.size(), Quantile(ahead_slow, 0.5), Quantile(ahead_slow, 0.9), Quantile(older_slow, 0.5),
                 Quantile(older_slow, 0.9), Quantile(held_slow, 0.5), Quantile(held_slow, 0.9), ahead_quick.size(),
                 Quantile(ahead_quick, 0.5), Quantile(older_quick, 0.5), Quantile(held_quick, 0.5));
        LOG_INFO("gpu.ring",
                 "ring timeline, the card (%u waits matched, %u not): the ring batch began on the card %.3f ms "
                 "after the wait's start (median; p10 %.3f, p90 %.3f), its ring work began %.3f after; ring work "
                 "%.3f ms (p90 %.3f); the batch went on %.3f ms after it (p90 %.3f); the wait ended %.3f ms after "
                 "the batch's end (p90 %.3f)",
                 matched, unmatched, Quantile(start_after, 0.5), Quantile(start_after, 0.1),
                 Quantile(start_after, 0.9), Quantile(ring_start_after, 0.5), Quantile(ring_own, 0.5),
                 Quantile(ring_own, 0.9), Quantile(after_ring, 0.5), Quantile(after_ring, 0.9),
                 Quantile(wake, 0.5), Quantile(wake, 0.9));
    }
    t.wait_spans.clear();
    t.waits.clear();
    t.window_start = now;
}

void NoteGameWait(GameWait where, u64 ticks) {
    GetOverlap().waits[static_cast<u32>(where)].fetch_add(ticks, std::memory_order_relaxed);
}

void SetParticleWaitsTimed(bool timed) {
    GetOverlap().particle_timed.store(timed, std::memory_order_relaxed);
}

// gpu_overlap_log: the game's frame ends here (its thread, after a submission with a flip); one line
// every ~5 s. "Own work" is the frame less the time blocked and the time in the Gnm calls; the
// walker's busy time is the reader's (gpu_reader_thread) or the time in those calls. "Overlap" =
// own work + walker busy - frame: zero or less when they run one after the other, the time saved
// by running together when positive.
void GameFlipSubmitted() {
    if (!OverlapOn()) {
        return;
    }
    Overlap& o = GetOverlap();
    std::lock_guard guard(o.lock);
    const s64 now = Ticks();
    ++o.game_flips;
    const u64 reader_flips = GetState().flips.load(std::memory_order_relaxed);
    const u64 behind = o.game_flips > reader_flips ? o.game_flips - reader_flips : 0;
    const auto take = [](std::atomic<u64>& value) { return value.exchange(0, std::memory_order_relaxed); };
    if (o.last_flip == 0) { // the first frame: the sums so far belong to the start
        o.last_flip = o.window_start = now;
        for (std::atomic<u64>& wait : o.waits) {
            take(wait);
        }
        take(o.call_ticks);
        take(o.reader_ticks);
        return;
    }
    o.frame_ticks += static_cast<u64>(now - o.last_flip);
    o.last_flip = now;
    ++o.frames;
    o.behind_sum += behind;
    o.behind_max = behind > o.behind_max ? behind : o.behind_max;
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    const double per_ms = static_cast<double>(frequency.QuadPart) / 1000.0;
    if (static_cast<double>(now - o.window_start) / per_ms < 5000.0) {
        return;
    }
    const double frames = o.frames;
    const auto ms = [&](u64 ticks) { return static_cast<double>(ticks) / per_ms / frames; };
    double waits[static_cast<u32>(GameWait::kCount)];
    double blocked = 0;
    for (u32 i = 0; i < static_cast<u32>(GameWait::kCount); ++i) {
        waits[i] = ms(take(o.waits[i]));
        blocked += waits[i];
    }
    const bool reader = ReaderOn();
    const double frame = ms(o.frame_ticks), calls = ms(take(o.call_ticks)), walked = ms(take(o.reader_ticks));
    const double busy = reader ? walked : calls;
    const double own = frame - blocked - calls;
    LOG_INFO("gpu.overlap",
             "overlap, %u frames, reader thread %s: frame %.2f ms (the game's flip to flip); the game's thread blocked "
             "%.2f ms (particle wait A %.2f, particle wait B %.2f%s, frame label at +0x1f2716 %.2f, flip pending "
             "%.2f, sceGnmSubmitDone %.2f), in the Gnm calls %.2f, its own work %.2f; the walker busy %.2f ms (%s), "
             "idle %.2f; overlap %.2f ms; the reader behind at the game's flip: %.2f flips on average, %llu at most",
             o.frames, reader ? "on" : "off", frame, blocked, waits[0], waits[1],
             o.particle_timed.load(std::memory_order_relaxed) ? "" : " [not timed]", waits[2], waits[3], waits[4],
             calls, own, busy, reader ? "on the reader thread" : "inside the game's calls", frame - busy,
             own + busy - frame, static_cast<double>(o.behind_sum) / frames, o.behind_max);
    if (ComputeFirst()) {
        LOG_INFO("gpu.overlap",
                 "overlap, gpu_reader_compute_first (a frame): %.2f compute calls taken ahead of graphics notes, %.2f "
                 "kept in their place by a wait not met, %.2f waits on memory looked at",
                 static_cast<double>(g_compute_ahead.exchange(0, std::memory_order_relaxed)) / frames,
                 static_cast<double>(g_compute_kept.exchange(0, std::memory_order_relaxed)) / frames,
                 static_cast<double>(g_compute_waits.exchange(0, std::memory_order_relaxed)) / frames);
    }
    o.frames = 0;
    o.frame_ticks = o.behind_sum = o.behind_max = 0;
    o.window_start = now;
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
