// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "base/types.h"

// Replay: a few frames of the live game recorded, then played back without the game
// (src/core/replay.cpp; the design: local\handoff\work\replay-design.md, 27/11/2026).
//
// Recording (--replay_record=<name> --replay_at=<s> --replay_frames=<N>): at the first call of the
// game into the command reader after a flip, once the run passed replay_at seconds, the command
// reader stops at a quiet point (nothing recorded or on its way, the card idle) and the recorder
// keeps the game's memory the card can see, its mappings and the renderer's own state (the
// registers, the pictures drawn on the card). Then, for N frames, every call of the game into the
// command reader and every wait of the command stream for a memory word, each with the pages of
// the card-visible memory written since the one before (and their bytes) and the time the game
// spent between calls. Files in local\captures\replay\<name>\.
//
// Playing (--replay=<name>): the port starts without the game, puts the mappings, the memory and
// the renderer's state back, and makes the same calls in the same order, with the same pages
// written before each and the same pauses between them; the waits get their bytes inside the
// walker, where they got them live. The walker's time per frame is reported at the end.
namespace Replay {

// A recording is being taken now / this run plays one.
bool Recording();
bool Playing();

// The command reader (src/libs/gnm_gpu.cpp), under its lock.
// Whether the recording is to start at this call (the run is past replay_at and a flip came since
// the last call); then the reader brings everything to a quiet point and calls Start.
bool StartDue();
// A recording asked for while the game runs (an F8 mark, moment_replay): `frames` frames from the
// next quiet point into `folder` (a full path). One at a time: asked again while one is being
// taken, the later one is dropped. A run can take many, one after the other.
void Request(const std::wstring& folder, u32 frames);
void Start();
void OnCallStart(bool compute);
void OnGraphics(const u32* draw_words, u32 draw_count, const u32* constant_words, u32 constant_count);
void OnCompute(u32 pipe, const u32* words, u32 count);
void OnSubmitsDone();
void OnPictureRelease(u64 address, u64 bytes); // applied between submissions
void OnEventEnd(); // the end of each of the four above
struct EventEnd {
    ~EventEnd() { OnEventEnd(); }
};
void OnFlip(); // the command stream reached a flip
// The port itself wrote these bytes of the game's memory (labels, end-of-pipe writes, copies the
// stream asks for: Renderer::NoteWrite). While recording, their pages are recorded at the next
// event whatever their bytes: the game may put back the bytes last recorded after the walker's
// write, and the replay's walker would leave its own there (twelfth review, R1).
void NotePortWrite(u64 address, u64 bytes);

// The renderer's WAIT_REG_MEM: before each test of the word (`first`: the first one), and once it
// is over (outcome 0 met at once, 1 met after waiting, 2 given up, 3 not met and not waited for).
void BeforeWaitTest(u64 address, bool first);
void AfterWait(u64 address, u32 outcome, u64 waited_us);

// main.cpp: plays the recording named by --replay. Does not return.
[[noreturn]] void Play();

} // namespace Replay
