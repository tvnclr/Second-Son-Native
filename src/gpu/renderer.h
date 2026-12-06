// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// The game's frame drawn by the graphics card (src/gpu/renderer.cpp), setting gpu_view=1.
//
// It follows the game's command stream and repeats every draw with Vulkan: the game's vertex and
// pixel programs translated to SPIR-V (gpu/gcn_spirv.h), into pictures of our own that stand for
// the ones the game draws into, with the state the registers ask for (depth and stencil tests,
// blending, culling, scissor, depth offset). The card reads vertices, indices and constants
// straight from the game's memory, which it is handed as one buffer, as on the PS4, where both
// processors share it. Textures come from gpu/textures.h; a picture one pass drew is the texture
// of a later pass.
//
// Compute programs run too, where the graphics stream or one of the compute queues dispatches
// them: they read and write the game's memory through the same buffer, and write textures.
//
// What it does not do yet: geometry and tessellation stages, the rarer primitive kinds, pixel
// programs that write textures, and writing the pictures back to the game's memory.
#include <string>
#include <vector>

namespace Host::Presenter {
struct Target;
}

namespace Gpu::Renderer {

// The replay (src/core/replay.cpp): the renderer's own state at a quiet point (the registers the
// stream carries between submissions, the memory look's heat, the global store, every picture
// drawn on the card, which never reaches the game's memory), and back into a renderer whose game
// memory is already in place. CurrentFrame: the renderer's frame number (the DLSS jitter follows it).
bool SaveReplayState(std::vector<u8>* out, std::string* error);
bool LoadReplayState(const u8* data, size_t size, std::string* error);
u64 CurrentFrame();

bool Enabled();
// Puts the compute programs of the game's own files into the cache of compute programs, once per
// pair of game folders (a marker file keeps which). Needs no window: only the settings and files.
void KeepPackPrograms();
// Hands every compute, pixel and vertex program of the game's shader packs to the translator and
// logs what it refuses (the setting scan_translate; no window, no card, the game is not started).
void CheckPackPrograms();
// A memory word some WAIT_REG_MEM of the command streams waited for while it was not met yet
// (for the log: who writes it). Any thread.
bool IsWaitedWord(u64 address);
// One packet of the graphics command stream, in submission order.
void OnPacket(u32 header, const u32* body, u32 body_words);
// gpu_fast_registers: from word `i` of a graphics command buffer, the run of packets that only set
// registers (SET_SH/CONTEXT/UCONFIG_REG, the NOP context write, INDEX_TYPE, NUM_INSTANCES), applied
// as OnPacket would; returns the word after the run (`i` when the packet there is another kind).
u32 TakeRegisterPackets(const u32* words, u32 count, u32 i);
// Whether TakeRegisterPackets is to be used (the setting, read once).
bool FastRegisters();
// One packet of a compute queue's stream (queues are numbered as the game's submits name them).
void OnComputePacket(u32 queue, u32 header, const u32* body, u32 body_words);
// A command buffer the game hands over, before its packets come one by one: the compute programs
// it dispatches that nobody has made yet go to the helper threads all at once (`queue` for a
// compute queue's buffer; graphics otherwise). Only when the game's files were not read (they give
// every program), after a program was found missing from them, or with gpu_foresee_always.
void Foresee(const u32* words, u32 count, bool compute, u32 queue);
// What was recorded is sent to the card and waited for. `settling`: the command stream is about
// to do something the game can see (write a label, copy memory), which stands for "the GPU got
// this far": everything before it has to have run, and has to have read the game's memory before
// the game reuses it. Without `settling` it is the end of one submission, which the game cannot
// see: the commands then wait for the next such point or for the end of the frame (the setting
// gpu_flush_submits sends them at once, as it used to be).
void OnSubmitEnd(bool settling = false, const char* by = nullptr);
// Whether draws or dispatches were recorded and not sent yet (OnSubmitEnd(true) would send them).
bool HasRecorded();
// How many recorded batches were ended and handed to the card so far (sent ahead or waited for):
// when it moves, everything recorded before went with the memory it reads taken.
u64 FlushCount();
// True while a batch sent to the card without waiting still has to write memory the game can
// read. A write of the command stream that tells the game "the GPU got this far" has to wait
// then, until Settle() or until this turns false by itself.
bool WritesLate();
// How many batches were sent to the card without waiting so far, and how many of them are known
// to have run and to have their writes back in the game's pages. A write of the command stream
// that was held back when SentCount() was n may be made once DoneCount() reaches n (or once
// WritesLate() is false).
u64 SentCount();
u64 DoneCount();
// Waits until everything sent has run and what it wrote is back in the game's pages (nothing
// to do while WritesLate() is false). For a packet that reads or copies the game's memory in
// the walker itself, after OnSubmitEnd(true), and for the end of the game's call that handed
// over the command buffers (`call_end`, only for the counts in the log).
void Settle(bool call_end = false);
// Waits for everything sent to the card, on both queues, even when nothing sent writes the game's
// memory: for the walker's own reads and writes of the global store, which drawing programs and
// fills on the card change (ds_append) without counting as memory writes (the Julgador, 06/12/2026).
void SettleStore();
// gpu_deliver_late: a mark for everything sent to the card so far (0 when nothing is on its way
// or the card cannot give marks), and a wait for one, which needs no lock: a helper thread waits
// there, then takes the walker's lock and settles if nothing was sent since.
u64 SentMark();
bool WaitMark(u64 mark);
// Whether a batch's writes to the game's pages are there as soon as the card reached its mark
// (the card copies compute writes back inside the batch, gpu_copy_back_on_card), so that a write
// held back when SentCount() was n may be made once WaitMark(m) succeeds for an m >= n. The marks
// count the batches as SentCount() does. Without it only Settle() makes those writes safe.
bool WritesBackByBatch();
bool ComputeQueueActive();
// The command stream wrote these bytes of the game's memory (a label, data, a copy): they reach
// the card's copy of the memory before the next batch runs.
void NoteWrite(u64 address, u64 bytes);
// The command reader holds its lock between submissions. Keep the images backing recorded work.
void ForgetPicturesIn(u64 address, u64 bytes);
// The game makes a call that hands over command buffers (a submit, a compute queue's doorbell):
// what the buffers' draws read was written before it.
void OnGameCall(bool compute);
// The game's call is about to return (gpu_times: the call's times go to the log).
void OnCallEnd();
// A submission of the game's starts or ends being walked: the time between the two is spent in
// here, the rest of a frame is the game's own (the pace report of the setting gpu_times).
void OnSubmitTime(bool starting, bool compute = false);
// A copy (or a fill with a 32-bit value) that the command stream asks the GPU for, made by the
// card at this point of the stream, with no wait. An end is the game's memory (an address) or
// the GPU's global store (`from_store` / `to_store`: a byte offset into it). False: not done
// (the card is not drawing, an end is outside what the card holds, the ends overlap, a fill
// that is not whole words): the caller then does it itself after OnSubmitEnd(true) and Settle().
bool CopyOnCard(bool from_store, u64 from, bool to_store, u64 to, u32 bytes);
bool FillOnCard(bool to_store, u64 to, u32 bytes, u32 value);
// True when the card may still have to write these bytes of the game's memory: a compute program
// or a copy that was recorded or sent and has not run yet writes there (whole buffers and 16 KiB
// pieces count, so it errs towards true). Such bytes are not yet what they will be in the game's
// pages: a copy from them has to be made by the card, or after Settle().
bool WritesPending(u64 address, u64 bytes);
// The GPU's global store as the card holds it (Gcn::kGlobalStoreWords words), for the packets
// that fill it or copy from it; null when the card is not drawing. Call OnSubmitEnd first.
u8* GlobalStore();
// The game dumps its occlusion counters into the block at `address` (EVENT_WRITE ZPASS_DONE):
// the dump at a block opens a query, the dump 8 bytes further closes it. The draws in between
// are counted by the card. Returns what the game should read as the query's count: for a closing
// dump, the last count the card gave for the same query (its result is not waited for); else 0.
u64 OcclusionDump(u64 address);
// A frame ends: the picture goes to the window.
// If deferred_window is supplied, send the frame to the card but leave the window present to
// the caller. The caller must keep another graphics flip from acquiring a window image first.
void OnFlip(Host::Presenter::Target* deferred_window = nullptr);
void PresentWindow(const Host::Presenter::Target& window);

} // namespace Gpu::Renderer
