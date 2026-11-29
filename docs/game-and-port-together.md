# The game and the port working at the same time

Plan for step 1 of the 144-frames-per-second goal (README, "Next step"). Written on 21/11/2026.

## Where the time goes (market at night, save 34, 21/11)

- One frame: 15.4 ms.
- The thread that reads the game's commands (the "reader"): 12.2 ms inside the game's calls.
- The game's own work: 3.2 ms. Today it runs **after** the reader, on the same thread: the game calls the submission, the reader processes everything, and only then does the call return.
- The card: 10.4 ms, at the same time as the other two (it waits for nobody).
- The look at the whole memory (once per frame, to find the pages the game wrote): **2.15 ms**, on a helper, while the game does its work. Today it is hidden behind those 3.2 ms.

## What the game does each frame (read on 19/11)

1. Sends the compute work.
2. Waits for the card to finish everything.
3. Sends the drawing frame and the screen flip.
4. Prepares the next frame (its own work).

With the reader on its own thread, the call of step 3 would return at once, and step 4 would run at the same time as the reader processes the draws. Step 2 still waits for the reader and the card. What can overlap is only step 4: about 3.2 ms in the market.

## What holds it back

The look at the whole memory has to happen **after** the game writes the next frame (step 4) and **before** that frame's first batch. With the reader on its own thread, the next submission is already in the queue when the reader finishes the draws: it then waits for the look (2.15 ms). That is what made the attempt of 19/11 gain nothing (at the time, the game's work was 1.5 ms and the look 2.1 to 2.8 ms).

- Only the reader on its own thread: an expected gain of about 3.2 − 2.15 ≈ **1 ms** per frame.
- With the look out of the way: up to about **3 ms** (from 15.4 to about 12.4 ms in the market).

## To get the look out of the way

What the whole look is for today:

1. Finding writes in parts of memory that no batch asked for. Since 21/11, each program asks for exactly what it reads (tables, buffers, indices: `gpu_touch_analysed`). What is left outside that is **the textures**: the texture cache decides whether a texture changed by the mark "nothing wrote here since frame N" (`chunk_written`), which comes from the looks.
2. Keeping the "hot" and "quiet" marks of each part (`chunk_heat`, `chunk_written`).

Idea A (new, cheaper): **the textures also ask for their parts at each batch**, like the buffers. Then the whole look is no longer required before the first batch. It becomes a safety sweep, on a helper and out of the way, which can even be split up (one piece of memory per frame) and only serves for writes in parts that no program or texture reads.

Idea B: the "alarm on the drawers" (protecting the pages against writing; `docs/tracing-by-protection.md`). It does away with the whole look, but requires changing a rule of AGENTS.md (hardware exceptions on the game's threads) and rewriting the game's instructions at load time. Shelved on 20/11 because on its own it was worth about 0.3 to 0.45 ms. Together with the reader on its own thread, it would be worth the look's 2.15 ms.

## Result of the audit (21/11, `--gpu_look_audit=1`)

The pages the whole look finds in each frame, sorted by what read their parts in the next frame:

| Place | Pages per frame | In parts the programs asked for (the batch finds them by itself) | Only in textures | Nothing read |
|---|---|---|---|---|
| Market at night | 9 to 14 | all | 0 | 0 |
| Tunnel with combat | 19 to 24 | all but 0 to 1 | 0 | 0 to 1 |
| City standing still | 13 to 16 | all | 0 | 0 |
| City turning the camera | 15 to 17 | all | 0 | 0 |

The whole look costs 2.15 ms per frame to find about 15 pages that each batch's requests would already find. In these places no texture was rewritten in place by the game. New textures already ask for their memory before going to the card (`AskRange` in the copy). A texture rewritten in place, like a video on a TV, is only found today by the whole look (the texture cache's "quiet" mark comes from the looks). So, in idea A, each texture used asks for its parts once per frame.

## Order of work

1. ~~**Measure what only the whole look finds.**~~ Done (above): nothing that each batch's requests do not find. With an audit, count at each batch the written pages the whole look finds and the batch's requests would not, and of what kind they are: texture, buffer or nothing read. If it is almost only textures, idea A solves it.
2. **Idea A, behind a switch.** Careful: asking Windows which pages were written also **clears** their write mark. A whole look running at the same time as a batch's requests could clear the mark of a page the batch needs before it goes to the card (that is why today the first batch waits for the look). So the whole look now **only reads** the marks, without clearing them, and serves only for the "hot" and "quiet" notes (`chunk_heat`, `chunk_written`) and for the textures rewritten in place. Carrying the pages to the card becomes the job of each batch's requests only: from the programs, from the texture copies and from the hot parts. With that the first batch no longer waits for the look, and its result is used when it arrives. Check with the validation, pictures, the tunnel with combat and `--gpu_sync_gap=2`, and the audit of lost pages (`--gpu_sync_whole_always=1`).
   Done on 21/11 (`gpu_look_read_only`, off): with a single thread it costs 0.3 to 0.6 ms in the market (the hot parts pick up what the whole look used to pick up); only turn it on together with step 3.
3. **The reader on its own thread, behind a switch.** With `gpu_look_read_only` turned on as well. Done on 21/11 (`gpu_reader_thread`, off; result below). Removed on 24/11 (it lost in every measurement); the code is in the git history up to commit `0c981f2`. (Update of 29/11: it was revived in a worktree on 27/11 for the processor-side work of the A3 sheets and lost again, so it is still not in `dev`. The "where the time goes" numbers in this file are the market of 21/11, 15.4 ms, not today's.)
4. If idea A is not enough, go back to idea B.

## Design of the reader on its own thread (notes of 21/11)

- **The game's entries** (`src/libs/gnm_gpu.cpp`): `CallStarts(compute)`, `SubmitGraphics(draw, constants)`, `SubmitCompute(pipe, stretch of the ring)` and `SubmitsDone()`. Today they all run on the game's thread, under the lock of the `gnm_gpu` state. The end of the call no longer waits for the card (`gpu_deliver_late`: a helper, the "gpu deliverer", does the writes that wait for the card).
- **With its own thread** (switch `gpu_reader_thread`, created on 21/11): each entry becomes a note in an ordered queue (type, pointers, sizes), and a "command reader" thread runs the same functions, in the same order. The game's call returns right after leaving the notes.
- **What the game observes** (mark writes, interrupts, the screen flip through `VideoOut::FlipReady`) happens when the reader gets there, as on a real card. The game already waits for these marks. `IsWaitedWord` is only used for the log.
- **The draw command lists** stay in the game's memory until the marks say the card has finished (the PS4 game does not reuse them before that). So they do not need to be copied.
- **The compute ring** (`sceGnmDingDong`, `src/libs/gnm.cpp`): right after the submission, the port writes in the ring's read pointer (`*queue.read_pointer = next_offset`) that everything up to there has already run, and the game can reuse that space. With the reader on its own thread, this write becomes one more note in the queue, done by the reader after the stretch (as on a real card). So there is no need to copy the ring's words.
- **The time measurement** (`OnSubmitTime`, "the game's own work") changes meaning: the time inside the call becomes only the time to leave notes.
- **Turn on `gpu_look_read_only` as well**, so that the reader does not wait for the look at the whole memory.
- **Risks:** a freeze if the reader waits for something only the game's thread does while the game waits for a mark from a note still in the queue; reading data the game has already rewritten. Check with the validation, pictures, the tunnel with combat and `--gpu_sync_gap=2`, and long runs in the city.

## First measurement (21/11, `gpu_reader_thread`)

Market, turned on together with `gpu_look_read_only`, against the default: 15.2 and 14.8 ms against 16.1 and 15.4 ms. The game now runs alongside (its work on the path drops from 3.0 to 1.8 ms), but the reader gets about 2 ms slower. The hot parts go from 0.4 to 2.0 ms, because the read-only look leaves more parts hot. The draws go from 6.3 to 7.7 ms, because the game and the reader fight over the processor. Next: measure without `gpu_look_read_only`; make the hot parts cheaper (look only at the ones the batches do not ask for); put the reader and the game's thread on different physical cores.

## Conclusion (21/11)

On its own, the separate thread also loses: 14.7 and 14.8 ms against 15.5 and 15.5 ms in the market, with the wait for the whole look rising to 1.6 ms. More important: the game's work on the path only drops from 3.0 to 1.8 ms. After waiting for the card to finish the compute work, the game runs one more stretch that depends on that result and cannot run alongside. The ceiling of this step is about 1.2 ms, not 3 ms. It steps aside from the plan: the options `gpu_reader_thread` and `gpu_look_read_only` stay ready and off, for when the rest gets cheap enough for that 1 ms to make a difference.

## The game waiting for the card (21/11, late at night)

- A processor profile in the market (`--cpu_samples`) showed that, of the game's roughly 2 ms on the thread that also reads the commands, **0.86 ms per frame** are spent in a single instruction of the game: a loop that reads the processor's clock until some time has passed (50 microseconds per round). The caller is a function of the game that waits for a counter in memory to reach a value, and repeats the loop until it does. It sits in the same stretch of the frame in which the game sends the compute work (`sceGnmDingDong`) and then waits for the result, before sending the draws and flipping the screen.
- This counter is one of the writes the port holds back until the card finishes (it writes memory the game reads). It is done by the "gpu deliverer" helper, after the card runs the batch.
- Measured (a new pace line, "the gpu deliverer's waits"): the helper waits for the card about **4.4 ms per frame**, in 2 to 3 waits, and the card still had about **7 batches** to run when each wait started. That is: at the start of each frame the card is still finishing the last batches of the previous frame (light, post-processing), and the game's compute work sits in the queue behind them. The game only feels part of this (the 0.86 ms), because the rest happens while the port reads the commands.
- On the PS4 this compute work runs on a queue of its own, at the same time as the draws. Here everything goes into a single queue of the card. A second queue is not simple: the copies of the game's memory to the card count on the order of a single queue (`SyncMemory`: what the game writes after a batch reaches the card's copy only after that batch).
- What reduces this wait: making the card faster, above all in the passes at the end of the frame, which depend on the picture's size (DLSS, or drawing with fewer pixels; `docs/dlss.md`). So the card already weighs a little on the frame today, by this path, even with the reader still slower than it.