# Design: tracking the game's CPU writes to GPU-visible memory with page protection (revised)

## Summary (for non-programmers)

1. Today, to know what the game changed in memory, the port asks Windows about the whole memory every frame. It is like opening every drawer of a huge cabinet every time to see what changed.
2. The new idea is to lock the drawers nobody has touched for a while. When the game opens one of them, an alarm goes off and only that drawer is noted.
3. The alarm has a flaw. When it goes off, Windows scribbles over a small piece of scratch space that some of the game's functions keep just below the stack.
4. Only about 200 of the game's 45 thousand functions use this scratch space. When the game is loaded, the port rewrites these few so that they keep the scratch space in a place where the alarm does not scribble.
5. If the alarm goes off at a point that was not rewritten, the game closes with a report. It never goes on with spoiled data.
6. The drawers the game uses every frame keep being checked the way they are today. Only the still ones are locked.
7. Before building anything, a cheap count in today's code says whether it is worth it. If the drawers "wake up" too much, the plan stops there.
8. The expected gain is modest: less than 1 ms on the main path. It also frees the helper (about 2 ms) to try the command reader on its own thread again.
9. Each step has a switch to turn it off and goes through the usual tests: flicker, pictures, camera turn and long runs.
10. The AGENTS.md rule changes only as much as needed: the resuming alarm applies only in the tracker, and never in game code that uses the scratch space without having been rewritten.

---

### Note on line numbers

`src/gpu/renderer.cpp` was being edited during this work.
- **Lines inside `SyncMemory` and earlier** are the research notes' numbers (file of 20/11 19:35). On 20/11 at about 20:00 these had moved by about +4: `SyncMemory` was at :2367, `Touch` at :2233, `EnsureMemory` at :1733, `Flush` at :3056 and the `TakeEarlyWholeLook` call at :2430.
- **Lines past :9000 are current (20:00) numbers:**
  - `EarlyWholeLook` :9396, `TakeEarlyWholeLook` :9419
  - `PresentAhead` :9495, `Present` :9587
  - the `EarlyWholeLook` calls at :9556 and :9631
  - `NoteWrite` :10520
  - `kStageBytes` :97, `kSyncChunk` :99
- **Treat the function name as the anchor.** Other files were stable while I read them.

---

## 1. Goal and measured motivation

**Goal.** Know which 4 KiB pages of the card-visible span the CPU has written, without asking Windows about the whole span each frame. The span is `[memory_base, +memory_size)`, set once in `EnsureMemory` (renderer.cpp:1729-1851, notes). Also close the gap stated at renderer.cpp:2385-2391 (invariant I1) for memory that is not hot.

**Today (problem statement and logs):**
- **The whole look.** `TakeWrittenPages` runs over about 3.6 GB (about 900k pages) once a frame. It runs on a `std::async` helper (`EarlyWholeLook`, :9396), or in `SyncMemory` when `sync_whole_due` is set (:2467-2471, notes).
- **Before each batch:** hot parts once per game call, and parts asked for (:2537-2563). That is about 350-490 questions a frame.
- **Cost:** about 2 ms on the main path plus about 2.1 ms on the helper. The whole look is why running the command walker on its own thread did not pay on 19/11.

**What the main path can actually save (the perf review's split, from `local\logs\tests\ssn.3.log:2626,:2631`):**

These logs rotate, so the line numbers hold as of 19:48 on 20/11. The laps are taken at renderer.cpp:2414-2427, :2471, :2547, :2563.

| Lap | Time per frame | Fate under this design |
|---|---|---|
| Whole look, main-path part | 0.2-0.3 ms | Removed |
| Hot parts | 0.3 ms | Kept |
| Parts asked for | 0.6 ms | Only its quiet share goes; nobody has measured that share |
| Taking the bytes (staging memcpy, late waits) | 0.6-2.6 ms | Unchanged |

- **Main-path ceiling: about 0.3-0.9 ms.** Each question costs about 1.2 µs whatever its size (addrspace.cpp:704-706), so the gain comes from asking fewer questions.
- **The helper's 2.1 ms is off the critical path**, except for the wait in `TakeEarlyWholeLook`. It matters for retrying the walker on its own thread, which README.md:141 caps at about 1.5 ms of overlap.
- **Not measured: a possible indirect gain.** Removing the whole look may speed up the hot looks, if Windows serialises write-watch questions behind one address-space lock (CHANGELOG.md:14).

**Correctness goal.** Every CPU write to a page that is not hot, made before a submit, reaches the mirror before the card reads it. Section 3 says exactly where hot memory keeps today's gap.

## 2. The red-zone problem and the chosen handling

### Facts

- **The kernel writes the frame over the red zone.** It writes the CONTEXT and EXCEPTION_RECORD directly below the interrupted `rsp` before any vectored handler runs. No user-mode handler can save those 128 bytes. This is general Windows knowledge; it is the rationale at crash.cpp:26-31 and docs/m1-contract.md:31, and M0 checks it.
- **Red-zone functions (census over every FDE function):**
  - eboot: 164. All are leaves (no `call`), all use `rsp`-based addressing, and 33 reach `[rsp-0x80]`.
  - libc.prx: 29. Four of them (`memcpy_s`, `memmove_s`, `wmemcpy_s`, `wmemmove_s`) address it through `rbp`; 5 make calls.
  - libSceFios2.prx: 5, all leaves.
- **Red-zone functions that store through a non-stack base:** eboot 148, libc 5, fios2 5, about 158 in all. Stores inside the live window number about 1403 + 21 + 83; the strict upper bound is 2166 + 26 + 108. libc's `memcpy` and `memset` are not red-zone functions.
- **Control flow (the red-zone review's jx.py):**
  - No branch enters the middle of any of the 164 eboot functions.
  - The 3 branches that leave them are tail calls after a full epilogue (0x80006a8b5, 0x8004cd1d2, 0x8004cdc62).
  - There are 8 `jmp reg` jump tables inside them, for example at 0x8001cf68a in 0x1cf4e0.
  - 0x6672b0 and the function containing 0x800673e20 take red-zone addresses into another register (`lea r8,[rsp-0x8]`).
  - About 45 `mov reg,rsp` exist (allocas, for example 0x8007b385b-0x8007b3865).
- **Code the port can parse:**
  - The EH tables give the function starts (eboot 42483, libc 2442, fios2 730).
  - There are dead FDEs: 3421 in eboot and 261 in libc, whose pc_begin points into `.eh_frame` itself.
  - FDEs cover about 97% of eboot's code.
  - There is no x86 decoder in the tree (third_party holds only the SPIR-V and Vulkan headers). Machine code is emitted only by hand, in src/core/thunks.cpp:117-165.
- **Faults inside port code called by the game** are not a red-zone hazard for the game, because the `call` already overwrote that area. They are safe only if port `PS4_ABI` functions (`sysv_abi`, src/base/types.h:19) use no red zone of their own. LLVM normally allows one for non-Win64 conventions, and CMakeLists.txt:42 passes no `-mno-red-zone`.

### Approaches compared

**(a) Per-site trampolines.** This is the legacy idea, written fresh (facts only).
- **Mechanism:** decode each function, run a liveness pass over the 128 red-zone bytes, and move every faultable instruction where a byte is live into a trampoline that lowers `rsp` by 128 around it.
- **Needs:** a decoder, a relocating re-encoder, the liveness pass, relays for sites shorter than 5 bytes, and an area within ±2 GB.
- **Cost:** about 1,500-2,300 sites, each paying a jmp, two leas and a jmp back.
- **Risk:** high. The liveness pass misses red-zone addresses held in another register (`lea r8,[rsp-8]`). Short sites need relays. The legacy build still left 7 eboot instructions it could not move (shad_log.txt:2884).

**(a') Function re-frame at load.** This one is chosen.
- **Mechanism:** copy each red-zone function that has any non-stack store into a code area next to its module, and rewrite it with one rule: virtual rsp = real rsp + 128.
  - Insert `lea rsp,[rsp-128]` at entry.
  - Add +128 to every `rsp`-based displacement (disp8 becomes disp32 where needed).
  - Where the function reads rsp as a value, add 128: `mov reg,rsp` becomes `lea reg,[rsp+128]`.
  - Where it writes rsp from a value, subtract 128: `mov rsp,reg` becomes `lea rsp,[reg-128]`. A load such as `mov rsp,[m]` is followed by `lea rsp,[rsp-128]`.
  - `push`, `pop` and `sub`/`add rsp,imm` are unchanged.
  - Insert `lea rsp,[rsp+128]` before each `ret` and each tail jump. `lea` does not touch the flags.
  - Re-target `rip`-relative operands and relative branches, always as rel32.
  - Copy jump tables, with entries recomputed against the new base, and point the copy's `lea base,[rip+table]` at the copy.
  - Place a 5-byte `jmp` to the copy at the original entry.
- **Why it is safe:** the red-zone data now sits above the real `rsp`, so a fault anywhere inside the copy is safe. No liveness pass is needed, which removes the `lea r8,[rsp-8]` blind spot.
- **Needs:**
  - The port's own decoder, which is needed anyway (see (c)).
  - A byte-level rewriter (ModRM/SIB displacement edits and rel32 branches), not a general assembler.
  - A code area reserved after each module image.
- **Size:** about 158 functions, 43k instructions in the eboot set, most copied byte for byte.
- **Refused (left to (c), or to (a) as a fallback):**
  - a reachable undecodable byte;
  - an unresolved indirect jump that does not match the table pattern;
  - a call that passes arguments on the stack (none in eboot, since all 164 are leaves);
  - 0x67 or EVEX (0x62) prefixes (Jaguar has no EVEX);
  - any read of its own code bytes.
- **Cost at run time:** two `lea`s per call. Negligible.

**(b) Hybrid: protect only cold memory.**
- **Mechanism:** a 256 KiB chunk (`kSyncChunk`, :99) that has stayed quiet long enough is made read-only. The first write faults and opens it. Hot chunks stay on write watch.
- **Needs:** no code rewrite on its own.
- **Risk:** on its own, every first write after a cool-down by one of the ~158 functions silently destroys its red zone. The red-zone review shows those writes happen on ordinary paths: streaming, district loads, fast travel.

**(c) Fault-time detector (fail-closed).**
- At fault time the bytes are already gone, so the detector cannot save a run. It can only turn silent corruption into a reported stop.
- It classifies whole functions. A function is at risk if it uses `[rsp-d]`, `lea` of an address below rsp, copies `rsp` into a register, has an unknown `rsp` change or an unresolved indirect jump, contains an unknown opcode, uses a 0x67 or 0x62 prefix, or matches a byte-pattern scan for `rsp`-based negative disp8.
- It needs a decoder but no rewriter.

**(d) A debugger helper process.**
- Unverified general knowledge: Windows forwards a first-chance exception to an attached debugger before it builds the user-mode frame, so a `DBG_CONTINUE` would leave the stack untouched.
- But every exception in the process then goes through the debugger and freezes the whole process, and developers can no longer attach a debugger.
- It is only usable if such faults are very rare. M0b measures it as a curiosity; it is not chosen.

**(e) Baseline: keep write watch and space out the whole look.** This widens I1's gap. It is the bar every step must beat.

### Choice

**(b) + (a') + (c), with (a) only for functions (a') refuses.**

- **Hot memory never faults** (b). That keeps faults rare.
- **Every red-zone function that can store is re-framed before the game runs** (a', in `Linker::Seal`). So the common path is safe by construction, not by testing luck. This follows the red-zone review's point 5: do not ship while any red-zone function can fault.
- **Anything not re-framed is fatal on fault** (c): refused functions, the 65 eboot and 3 libc FDE starts the listing could not decode, and code outside every FDE. Re-framed copies are registered as safe ranges (red-zone review point 16).
- **A run-time audit counts each resumed game `rip`** and is checked offline against the listings, so "no at-risk rip was ever resumed" becomes a logged fact.
- **Order:** the census gate (M2) comes before any decoder work, because the gain is modest (section 4).

**Why not the first draft's "detector first, patch what it names":** test runs cover only what was played, and a detector firing in play is a crash (red-zone review point 5).

**Where (a') lives:**
- **Decoder:** `src/loader/x86_decode.{h,cpp}`, written from the Intel and AMD manuals. It covers legacy, REX and VEX encodings, SSE4a, and the two-immediate EXTRQ/INSERTQ forms (906 EXTRQ uses in eboot).
- **Classifier and re-framer:** `src/loader/red_zone.{h,cpp}`.
- **Function starts:** from `.eh_frame_hdr`, through the existing pointer decoder (src/kernel/module.cpp:254-308), skipping the dead FDEs.
- **Code area:** reserved right after each image in `Linker::MapModule` (linker.cpp:140-217). The next-module base at :163 moves past it.
- **When it runs:** filled in `Linker::Seal` after `Tls::PatchCode` (:369-373), so the copies already contain the `gs:` TLS loads. It is then protected RX with the segments (:374-382), followed by the icache flush (:383-384).
- **Crash reports** map a copy's `rip` back to its original address.

## 3. Data flow

### New module `src/core/write_track.{h,cpp}`

**Everything the handler reads is immutable after publish.** {span base and size, per-chunk arrays, at-risk `rip` ranges, safe copy ranges, guest stack table} live in one struct published with a release store and never freed. Runtime::Shutdown ends with TerminateProcess (runtime.cpp:111-112). A module loaded later gets a new table swapped in, never an edit in place.

**Per chunk** (one per 256 KiB; about 14.7k for 3.6 GB):
- `std::atomic<u8> state` ∈ {`Open`, `Arming`, `Armed`, `Opening`, `Pinned`}. `Pinned` means never armed; the chunk is always looked at as hot.
- `std::atomic<u64> armed_mask`: which of its 64 pages the tracker made read-only.
- `std::atomic<u16> busy`: port writers between `Open` and `Wrote`.

**Global atomic bitsets:**
- `opened_chunks`: one bit per chunk, set by every open.
- `forced_pages`: one bit per page, about 112 KiB, with a `forced_chunks` summary bit per chunk so draining costs in proportion to what was written (perf review).

**Fresh ranges:** a small vector under `fresh_lock` (taken only by AddrSpace, under its mutex, and by `SyncMemory`), holding ranges committed again.

**Init.** `Track::Init(base, size)` is called from `EnsureMemory` next to :1817. It refuses a span that is not wholly inside the arena's write-watch reservation; otherwise GetWriteWatch fails silently (addrspace.cpp:710-713). Every arming run is clamped to `[memory_base, memory_base + memory_size)` (sync review F6).

**Renderer-owned, per chunk:**
- `chunk_heat` and `chunk_written`, as today.
- `cold_frames`, to decide arming.
- `armed_at`, for hysteresis.

### Granularity

- **Arm and open** per chunk, with one VirtualProtect per run of eligible pages. Adjacent chunks that cool together may share one call.
- **Copy** at 4 KiB, unchanged (I13). `chunk_written` stays for the texture cache.

### The state machine (fixes sync review F1-F4 and red-zone review points 1, 2, 4, 9)

**Rules:**
- `Arming` belongs only to the armer. Nobody else ever leaves `Arming`, and no one CASes `Arming`→`Opening`.
- Openers that see `Arming` or `Opening` wait. They spin with `_mm_pause` about 64 times, then call `SwitchToThread`, then `Sleep(1)`, then retry.
- I do not use WaitOnAddress in the handler, to stay off ntdll's internal wait lock.
- Arming is bounded and takes no lock after its CAS, so waiters always progress. They also yield, so game-thread priority and pinning cannot starve the armer (pthread.cpp:168-171, :184-187, :243).

**Armer** (helper thread, see below). Per candidate chunk:
1. Take AddrSpace's mutex. This is the only lock it takes, and it takes it before the CAS.
2. `VirtualQuery` the chunk ∩ span.
   - If any committed page is writable and executable, mark `Pinned`.
   - If the chunk overlaps a registered guest stack, mark `Pinned`.
   - Otherwise eligible pages = committed, exactly `PAGE_READWRITE`. Pages without write rights need no tracking.
   - Record this before the CAS (sync review F5, red-zone review 8).
3. CAS `Open`→`Arming` (seq_cst). Then re-read `busy` (seq_cst). If it is above 0, store `Open` and skip.
4. Store the full `armed_mask` (release) **before** any VirtualProtect.
5. `VirtualProtect(PAGE_READONLY)` each run, checking every result. On a failure, put back the runs already done, clear the mask, store `Open`, mark `Pinned`, and count it.
6. Run `TakeWrittenPages` over the chunk after protecting (I2).
   - If it finds pages: put them in `forced_pages`, undo the protection, clear the mask, store `Open` and set `opened_chunks`. The chunk stays hot (sync review F3).
   - Otherwise store `Armed`.
7. Release the mutex.

**Port writer `Track::Open(addr, size)`.** It is never called inside the handler, and works on any thread. For each chunk in range ∩ span:
1. `busy.fetch_add(1, seq_cst)`.
2. Loop on the state:
   - `Open` or `Pinned`: proceed.
   - `Arming` or `Opening`: wait.
   - `Armed`: CAS to `Opening`. The winner sets RW on the `armed_mask` runs (each result checked; a failure is fatal through Crash with GetLastError, because a writer must never continue on a read-only page). It then clears the mask, sets `opened_chunks` and stores `Open`.
3. `Open` returns only when every chunk is `Open` (sync review F1-D).

**`Track::Wrote(addr, size)`.** Sets the `forced_pages` and `forced_chunks` bits, then `busy.fetch_sub`.

**Why `busy` and the armer cannot both win.** The writer increments `busy` before it reads the state; the armer CASes before it re-reads `busy`. Both are seq_cst, so one of them always sees the other.

**AddrSpace paths inside the span.** These are `Commit` (including its undo), `Protect`, `Decommit` and `Release` (addrspace.cpp:556-688). Each runs inside a scoped `Track::Guard` that opens the chunks on entry and always runs `Wrote`-style bookkeeping on exit (sync review F4).
- The armer holds the same mutex, so these paths never see `Arming`.
- **After `Commit`:** the range goes into `fresh`, and the mirror gets a zero fill on the card. Zero pages are never staged (perf review).
- **After `Decommit` or `Release`:** clear the `forced_pages` and `armed_mask` bits of the range, and log the range (sync review F8).
- **After `Protect`:** the chunk stays `Open`. The armer later sees the game's rights through VirtualQuery and arms only what is exactly RW.

**Lock order:** `Kernel::Memory` lock → AddrSpace mutex → `fresh_lock`. The handler takes none of them.

### Fault handler

`Track::OnFault`, called first inside Crash's `VectoredHandler` (crash.cpp:282), and never from `UnhandledFilter` (:286).

At `Track::Init`, after the Vulkan device exists, Crash's handler is re-registered at the head. One test fault is then made on a guest thread and one on a host thread, and the round trip is logged (red-zone review 12).

1. Return "not mine" in any of these cases:
   - the code is not `EXCEPTION_ACCESS_VIOLATION`;
   - the access type is 8 (execute);
   - the address is outside the span;
   - the thread-local re-entry flag is set (a trivially initialised `thread_local`).

   Traps such as `int 0x44` report an address near 0, so they never reach Track (red-zone review 13; covered by a unit test).
2. **Red-zone gate.** If `rip` is in game code (image area) and lies in an at-risk range (fail-closed: not in a safe or analysed range), return "not mine".

   Also if `rsp` is within 16 KiB of the thread's `stack_low` (red-zone review 14). Crash then reports the case, with an added line giving the chunk state and the original function address.
3. For each chunk covering `[addr, addr+512)` ∩ span (stores across a page or chunk boundary, `fxsave`), run the open protocol above, waiting rather than re-faulting.
   - Any non-execute access type on an armed page counts, in case a read-modify-write is reported as a read.
   - If VirtualProtect fails, record GetLastError in a per-thread slot, mark the chunk `Pinned` and return "not mine" (red-zone review 9).
4. **If the chunk is already `Open` or `Pinned`** (another thread won; red-zone review 1, sync review F1 point 4):
   - if the page's `armed_mask` bit is still set, open it;
   - otherwise `VirtualQuery` the page: if it is now writable, resume; if not, return "not mine".
5. **Repeat guard:** a per-thread counter keyed on (rip, address). More than 3 identical faults in a row go to Crash.
6. **Rip audit:** for a game `rip`, count it in a fixed 4096-entry atomic open-addressing table (overflow counted), logged at exit and every N minutes.
7. Return `EXCEPTION_CONTINUE_EXECUTION`.

**Handler rules:** no allocation, no logging, no floating point (it runs with the game's MXCSR and x87 control word 0x037F, guest_thread.cpp:138-139), and no renderer, AddrSpace or Kernel::Memory lock. It calls only `VirtualProtect`, `VirtualQuery`, atomics, `SwitchToThread` and `Sleep`.

**Guest stacks.** `GuestThread::Create` (guest_thread.cpp:204-242) records `[stack_low, stack_base)` in a fixed lock-free table before the thread runs game code. The armer refuses chunks that overlap it. The M2 census also samples `rsp` against the span to catch stacks the game builds itself, such as fibers (sync review F10).

### Who arms, and when (perf review section 3)

- **Present and PresentAhead** (:9587, :9495), under the walker lock, update `cold_frames` and pick candidates. A candidate has had `chunk_heat == 0` for at least `gpu_track_cool` frames (default 300, a separate setting from `gpu_sync_heat` 60, runtime.h:168), and is not `Pinned`.
- **Hysteresis:** a chunk that wakes within `gpu_track_rewake` frames of being armed becomes `Pinned` for the session, and is counted.
- **At most `gpu_track_arm_cap` runs a frame**; the rest carry over. Late arming is always safe.
- **The list goes to a helper** (the same `std::async` pattern as `EarlyWholeLook`, :9396), not the main path.
- **First arming** of all chunks is spread over several frames by the cap.
- **Optional open-ahead** (`gpu_track_ahead=k`, default 0): a fault in chunk n, when chunk n−1 woke in the last few frames, opens n..n+k.

### Each batch: `SyncMemory` (renderer.cpp:2363-2719, notes) with `gpu_track_protect` ≥ 1

1. **Drain `fresh`.** Record `vkCmdFillBuffer(0)` on the mirror into the batch's `sync` command buffer, ahead of the copies. A fill overlapping `late_flags` or `late_copied` goes through the same check as a copy region (I5).
2. **Drain `opened_chunks`** by exchanging each word. For each chunk:
   - set `chunk_heat = SyncHeat()` and `chunk_written = frame` (stamping early is conservative for the texture cache);
   - add it to `call_opened`, the chunks opened since the current game call began, cleared when `submission` moves (:10279, notes).
   - `Open()` never touches `chunk_heat` from other threads (sync review F3).
3. **Drain `forced_chunks`, then `forced_pages`** by exchanging each word, **before** any staging memcpy (I2).
   - Add the pages as 4 KiB regions, where the noted ranges are added today (:2590-2593).
   - Set `chunk_written = frame` and the chunk's heat (sync review F3).
4. **Looks:**
   - hot runs, once per game call as today (:2537-2546);
   - `call_opened` chunks, **every batch** (sync review F7);
   - asked chunks, skipped only when an atomic read shows `Armed` (sync review F2);
   - `must_look` ranges, skipping only the parts in `Armed` chunks.
5. **Unchanged:** the late_flags/late_copied checks and `LeaveOut` (:2623-2671), staging (:2679-2692) and the barriers (:2693-2717). So I3, I4 and I5 hold. The new regions enter the same `regions` list before these checks.
6. **Large copies.** While M3's decommit test has not passed, ranges committed again are never copied through the over-64 MiB path that reads `host_memory`. They are split across batches instead (sync review F8).

### Coverage invariant (sync review F2)

Every chunk is in one of three groups: `Armed`, looked at as hot (heat > 0, `Pinned`, or in `call_opened`), or in the **cold-unarmed set**.
- The cold-unarmed set is looked at once a frame, as one run list on the helper, in place of today's whole look. It shrinks as arming proceeds.
- The full whole look is off only when that set is empty.
- On top of that, a **sparse safety-net whole look** runs on the helper every `gpu_track_whole_every` frames (default 60), and nothing waits on it. Pages it finds in `Armed` chunks are counted as `missed`, which must stay 0. It also catches kernel or DMA writes, if those set write-watch bits (M5).

### Hot memory

What stays as today: a hot page written by another thread between two batches of one game call, and reached only through a pointer, arrives a call late (renderer.cpp:2385-2391). `gpu_ask_hot` helps there. `gpu_track_hot_every_batch` is an option to cost in S5. So I1 is closed for memory that is not hot, and unchanged for hot memory.

### Writes that are not the game's own stores

| Writer | Where | Handling |
|---|---|---|
| Walker `Write32`/`Write64` (labels, EOP/EOS/RELEASE_MEM, COPY_DATA, WRITE_DATA) | src/libs/gnm_gpu.cpp:109-134, :387-494 | `Open` before the memcpy, `Wrote` after. `NoteWrite` stays (I8). |
| Deliverer thread `RunLate` | gnm_gpu.cpp:225-233, :780-802 | Same. It runs under the walker lock (:783-796). |
| CPU DMA fill, memmove copy, occlusion dumps | gnm_gpu.cpp:588-589, :608, :651-653 | Same |
| Gnm packet builders | src/libs/gnm.cpp:93-107, :146-147, :706-709 | Same, if the S1 census shows command buffers inside the span |
| libc HLE `memcpy`/`memset` | src/libs/libcinternal.cpp:681-690 | Same |
| `ReadAt` (overlapped ReadFile) | src/kernel/fs.cpp:180-218 | Mandatory `Open`/`Wrote`. Also: on `ERROR_NOACCESS` (998), count it, log it loudly and redo that piece through a host bounce buffer. The `done > 0` break at :205-207 must not swallow it (red-zone review 3). Short reads that are not at end of file are counted. |
| `/dev/random` (BCryptGenRandom) | fs.cpp:274-285 | `Open`/`Wrote`. It probably faults in user-mode system DLL code, which is resolvable anyway (red-zone review 15). M5 checks. |
| getdents, videodec planes, savedata results | fs.cpp:1025, :1042; src/libs/videodec.cpp:152-157, :284-285; src/libs/savedata.cpp:676-693, :792-793 | `Open`/`Wrote` |
| Other `PS4_ABI` out-parameters | e.g. src/kernel/memory.cpp:270 | Fault in port code. Resolved by the handler (host `rip`). Safe once S0 proves `-mno-red-zone`. |
| Host threads | — | Resolved the same way (Windows ABI, no red zone). The SEH scanners (renderer.cpp:7382-7439, notes) only read, and reads do not fault on read-only pages. |
| Card writes (copy-back pass, `CopyBack`, `CardCopy`) | renderer.cpp:3078-3106, :2845, :2944-2951 (notes) | DMA ignores protection, so no fault and no copy (I7). `StampWritten` (:2304-2324, :3122) stays. |
| Memory manager | src/kernel/memory.cpp:154, :168, :217, :393, :401 → AddrSpace | Covered by `Track::Guard` inside AddrSpace (above). Release is now included. |

**Copy-back race (I6).** A CPU write after the look and before the copy-back is still lost (renderer.cpp:2822-2830). It is now counted, as an open in a chunk that overlaps a `copy_back` range on its way. Fixing it is out of scope.

**Existing hazard, noted.** A page decommitted between a look and the staging memcpy causes an access violation in port code. That is true today too; the Guard's clearing of `forced` bits narrows it, and it is logged.

## 4. Expected cost and gain per frame

### Working cost figures (from the perf review; M4 replaces them)

| Event | Estimate |
|---|---|
| Fault round trip | 3-8 µs |
| Open (read-only → RW) | 2-5 µs |
| Arm (RW → read-only, with TLB shootdown) | 5-15 µs |
| Look at arming time | 1.2 µs |
| One full wake-and-cool cycle of a chunk | about 20 µs |

The 9800X3D has AVX-512, so the extended-state CONTEXT the kernel copies is larger than on older CPUs.

### Hot pages

They sit in hot chunks and are never armed, so they never fault. Hysteresis pins chunks that keep waking, which turns pattern B below into pattern A.

### Scenarios and their mitigations

| Pattern | Cost before mitigation | Mitigation |
|---|---|---|
| A. Buffers reused within the cool time | Under 0.1 ms | — |
| B. A ring or frame heap whose reuse period is longer than the cool time: about 21-33 chunks a frame (1383 pages a frame, ssn.3.log:2515; the legacy build saw about 130 blocks of 64 KiB) | About 0.4-0.7 ms, i.e. break-even | Pinning after `gpu_track_rewake` |
| C. Streaming or camera-turn bursts: 80-200 chunks | 1.6-4 ms of faults in the burst frame, then an arming echo about 300 frames later | Open-ahead cuts the faults; the arm cap spreads the echo; arming runs on the helper, not the main path |
| D. Many threads on one freshly cooled chunk | Repeated round trips | Losers wait in the handler instead of faulting again |

### VirtualProtect calls per frame

About (chunks woken) + (port-writer opens of armed chunks) + (arms, at most the cap) + (arms undone because the arming look found writes).

### Smaller costs

- The `forced` drain is proportional to what was written, thanks to the summary bits.
- Fresh commits cost one card fill, not a staging copy.

### Gain

- 0.3-0.9 ms on the main path.
- The helper's 2.1 ms becomes about 35-70 µs a frame (the sparse safety look), plus the cold-unarmed list while warming up.
- Possibly faster hot looks, if the address-space lock was the bottleneck (unmeasured).
- It enables S7, worth at most about 1.5 ms.

### Break-even rule (from M2)

Per the perf review, use about 20 µs per wake plus cool, pessimistic.

| Steady wakes + cools per frame | Outcome |
|---|---|
| About 5 or fewer | Go ahead |
| About 25-45 or more | Stop, unless the offline replay shows hysteresis or open-ahead brings it to about 5 or fewer |

The burst peak in the camera-turn run decides whether open-ahead and the arm cap must be on before S4.

### M2 result (20/11/2026, first cut)

`--gpu_track_census=1`, 240 Hz, monitor 1, reports after second 40 (each report averages a pace window):

| Run | Reached 300 quiet frames | Woke after 300 | Sum per frame | Peak wakes | After 60: reached / woke |
|---|---|---|---|---|---|
| City, save 10, walking, camera turn 0.6 s every 5 s, 180 s | 0.42 | 0.35 | **0.77** | 4.64 | 0.52 / 0.40 (peak 4.68) |
| Tunnel combat, save 06, 120 s | 0.05 | 0.02 | **0.07** | 0.98 | 0.09 / 0.04 (peak 0.98) |

- Both runs are far below "about 5 or fewer": **go**. The offline replay is not needed.
- The 60-frame cool time gives almost the same counts, so the cool time is not sensitive.
- The page-finding pace in the same runs: city hot parts 0.4 ms, asked parts 0.7-0.8 ms, 480-490 questions a frame over ~390k pages; tunnel whole look 0.5 ms, hot 0.1-0.2 ms, asked 0.4 ms.
- Lap-2 split (same day, `tools\speed.ps1 -More --gpu_track_census=1`, one run each):

| Run | Asked parts, total | Questions only about parts quiet 300+ frames | Other questions | Parts asked about: quiet / not |
|---|---|---|---|---|
| City, camera turns (scene `turn`), from second 23 | 0.56 ms | 151 a frame, 0.22 ms | 58 a frame, 0.34 ms | 2,697 / 565 |
| Tunnel combat, from second 50 | 0.38 ms | 104 a frame, 0.15 ms | 47 a frame, 0.23 ms | 1,783 / 356 |

- So the alarm would remove about 0.2 ms of asked questions outright, and narrow the mixed ones (83% of the parts asked about are quiet), for at most about 0.3-0.45 ms in the city. The tunnel is card-bound (card 9.9 ms against walker 9.3 ms), so processor time saved there does not shorten the frame.
- **Decision (20/11/2026):** the count gate passes, but the measured gain is the low end of the 0.3-0.9 ms estimate, about 3% of the city frame, for the riskiest change in the plan (faults that resume in game threads, re-framing about 160 game functions). The plan is **shelved**: no M3-M5/S steps. The counters stay (`--gpu_track_census=1`) to measure again if the walker's other costs drop and this becomes the largest one. The guest `rsp` sample was not taken.

## 5. Staged plan

**Every step:**
- needs the owner's PLAU;
- updates README.md and CHANGELOG.md;
- is one step at a time.

New settings go in src/core/runtime.h (next to :133-243) and src/core/config.cpp (next to :267). Every default is off until its step has passed. Small test programs are `src\tests\*_test.cpp`, built with `tools\check.ps1 -Exe` (AGENTS.md:27).

**Tests for every running step:**
- `tools\flicker_test.ps1` ends in `PASS`;
- `--vk_validation=1` is clean;
- pictures with `tools\shots.ps1` are unchanged;
- camera-turn runs with `--pad_turn --pad_turn_every=4 --gpu_hitch_ms=25`;
- long runs of 30+ minutes on the test saves (01, 02, 03, and the tunnel-combat 06 and city 10 saves the perf review used).

From S4 on, add dedicated runs for fast travel, district loads, cutscenes and save loads.

**If a step fails twice with no cause found,** stop and read the references (docs\PROJECT.md table, then the legacy build's facts).

| Step | What | Off switch | Measure | Stops the plan if |
|---|---|---|---|---|
| **M2 (first, the gate)** | Counters in today's code. **Wakes:** chunks found written while their heat was 0, counted inside the shared `look` lambda (:2397-2400) and in `TakeEarlyWholeLook` (:9419ff), testing heat before it is assigned. **Cools:** heat going 1→0 (:2511 and the early-look rebuild). Lap 2 split into quiet and hot questions and time. A dump of each frame's woken chunk ids for an offline Python replay of the cool time, hysteresis, open-ahead and cap. A sample of guest `rsp` values against the span. | `gpu_track_census=0` | Saves 10 and 06, plus a camera turn | Steady wakes + cools ≥ about 25 and the replay cannot bring them to about 5 or fewer, or the quiet share of lap 2 is about 0 |
| **M3** | Standalone Vulkan test. Import host memory, VirtualProtect part of it read-only, have the card fill and copy into it, read on the CPU, unprotect. Then decommit, recommit, write on the CPU, and have the card copy through the import and compare (sync review F8). | — | Works? Validation messages? | VirtualProtect on imported pages fails or breaks card writes. A failed recommit check keeps the "never through `host_memory` for recommitted ranges" rule and is reported as an existing bug. |
| **M4** | Standalone. Fault and VirtualProtect cost with 8 threads writing other pages, plus 1 thread looping GetWriteWatch over a 3.6 GB reservation. 16 threads on one armed chunk. | — | µs per fault, open and arm (4 KiB and 256 KiB), and what each costs the GetWriteWatch thread | M2 counts × M4 cost ≥ the M2 saving |
| **M5** | Standalone. Overlapped ReadFile and BCryptGenRandom into a read-only page and into a write-watched page, followed by GetWriteWatch. | — | Error code, short read or fault? Does the kernel set watch bits? | Informative |
| **M0** | Standalone. Write a pattern into `[rsp-128..-8]`, store to a read-only page, resume from a VEH, check the pattern. Also: a store across a page boundary, a read-modify-write access type, and whether YMM/ZMM upper halves, MXCSR and the x87 control word survive. **M0b:** cost of an attached debugger round trip. | — | Yes/no per case. The overwrite is expected, which proves the test can fail. | If the red zone survives, re-plan with a simpler design |
| **S0** | `/clang:-mno-red-zone` on CMakeLists.txt:42, plus a test that disassembles ssn.exe and fails on any `[rsp - 0x` in a function that has no frame (red-zone review 7) | Revert the one flag | The test fails before the flag and passes after; flicker, shots | The test cannot be made to pass |
| **S1** | `write_track` bookkeeping: `Open`/`Wrote` in every writer in section 3, `Track::Guard` in AddrSpace (including Release), fresh zero fill on the card, ReadAt NOACCESS and short-read counters, a census of `Open` per call site in the span. Protection off. | `gpu_track_port_writes=0` | Standard tests | Flicker FAIL with no cause after two experiments |
| **S2** | Decoder plus classifier, run at `Linker::Seal`, **report only**. Builds the at-risk, refused and safe tables. | `cpu_red_zone_scan=0` | Offline over local\game-bin: lengths and operands match llvm-objdump (clean.asm, libc.asm, fios2.asm) for every instruction in FDE functions, with EXTRQ/INSERTQ as named cases. Counts 164/29/5, and ≥ the byte-pattern scan. | Unexplained mismatches |
| **S3** | Re-frame (a') of every red-zone function with a non-stack store, with protection still off. Per-site (a) only for refused functions that have window stores. | `cpu_red_zone_reframe=0`; `cpu_red_zone_poison=1` (test runs only) fills the decoded bytes of the original bodies with `int3` to prove nothing enters them | Offline structural check: decoding each copy gives the original's instructions with the +128 rule applied. Standard tests and long runs identical to before. Crash reports map copy rips back. | Behaviour changes. Or refused functions with window stores remain that per-site cannot handle; those stay detector-fatal, and S4 must then show they never fault, or the plan stops. |
| **S4** | Tracker in **verify mode**: state machine, handler, helper arming, the cold-unarmed list, with the full whole look still on every frame. **Before S4:** a state-machine stress unit test (16 threads writing while arming and AddrSpace churn run, checked against a reference) must end with 0 fatal stops and 0 wrong states. | `gpu_track_protect=0` (2 = verify) | `missed` = 0. A VirtualQuery audit at Present (every page with a tracker bit is read-only; every `Open` chunk is RW). NOACCESS = 0. Detector firings = 0. Rip audit clean offline. Faults, opens and arms per frame. `open_retry` count. Standard plus dedicated runs. | `missed` > 0 or an audit failure with no cause after two experiments; any detector firing in a non-re-framed function that cannot be fixed |
| **S5** | `gpu_track_protect=1`: the whole look is replaced by the cold-unarmed list plus the sparse safety look; asked looks skip `Armed` chunks. Tune `gpu_track_cool`, `_rewake`, `_arm_cap`, `_ahead`, `_whole_every`; cost `gpu_track_hot_every_batch`. | `gpu_track_protect=0` | `frame_sync_ms`, laps 0-2, helper time, hitches over 25 ms in the camera turn, faults per frame, the safety look's `missed` | No net main-path gain against M2/M4, or more hitches than write watch |
| **S6** | Default on | Same | Long runs on all saves | Any regression |
| **S7** | A separate plan: the command walker on its own thread again | Its own switch | — | — |

**Measurement order:** M2 → M3 → M4 → M5 → M0. S0 is independent and can go early.

## 6. Proposed AGENTS.md change

Replace AGENTS.md:19 with:

> - **A resuming hardware exception, on a game thread, only in the write tracker** (`src/core/write_track.cpp`, switch `gpu_track_protect`): only a write fault on a page the tracker itself locked, inside the range of the game's memory the card reads, may be resolved and resumed; any other fault stays fatal and is reported by `Crash`. The PS4 code keeps data in the 128 bytes below the stack pointer and Windows writes there when it delivers the exception. So: (1) the game functions that use this area and write to memory are rewritten at load time (`Linker::Seal`), in a copy of their own that keeps this area above the stack; (2) a fault in a game function that uses this area without being rewritten, or in game code that was not analysed, is fatal, never resumed; (3) the port's functions called by the game are compiled with no red zone (`-mno-red-zone`, with a test that fails if one shows up); (4) writes by the port itself and by Windows to the game's memory (packets, file reads, random numbers, mappings) unlock the page before writing, without relying on a fault. Apart from that, no tracking memory by page faults.

Also:
- update docs/m1-contract.md:31 (English, same content);
- update the comment at src/core/crash.cpp:26-31;
- record in docs/m1-contract.md:36 that game code is now rewritten in two ways: TLS in place, and the red-zone re-frame copies.

AGENTS.md:7 needs no change, because the decoder is written in the project. If the owner would rather use a decoder library, that is his call under rule 7.

## 7. Risks, unknowns, and what must be measured first

1. **Whether it pays at all (M2, first).** The ceiling is 0.3-0.9 ms on the main path. A heap with a long reuse period, or streaming bursts, can cost as much as it saves. No decoder work starts before M2 passes.
2. **Imported host memory under VirtualProtect, and decommit (M3).** If NVIDIA's pinned import refuses protection changes or breaks card writes, the design is dead as written. The decommit and recommit behaviour may also reveal an existing bug.
3. **Cost per fault and per arm, with contention (M4).** No measured figure exists anywhere; the legacy CSV timing columns are 0. Shootdowns and the address-space lock only show up with many threads.
4. **Correctness of the re-framer (S3).**
   - Jump tables are rewritten (8 in the eboot set, including 0x1cf4e0, one of the riskiest functions).
   - Other code must never enter an original body. jx.py found no such branch; poison mode tests it.
   - The 5 libc red-zone functions with calls are refused unless their calls pass nothing on the stack.
   - The game's C++ unwinder never sees the copies, because the eboot set is all leaves. Calls inside libc copies are refused for this reason too.
5. **Decoder errors** (S2: EXTRQ immediates, data inside functions such as FUNC_6edc90). Fail-closed classification and the byte-pattern union mean an error causes a false stop, never a silent resume.
6. **Code outside the tables.** The 65 eboot and 3 libc starts the listing could not decode, about 3% of eboot outside FDEs, and refused functions are detector-fatal. The S4 detector count and the rip audit show whether they ever fault.
7. **Kernel writers (M5).** A missed `Open` makes ReadFile fail; the NOACCESS retry plus its counter contain this. M5 also tells whether write watch sees file reads today (a possible existing hole).
8. **Concurrency.** The state machine has to pass the S4 stress test. SuspendThread by the sampler (sampler.cpp:232-241) or by Crash's dump can freeze an opener; waiters yield, so the delay is bounded. Nothing in src calls TerminateThread.
9. **Other vectored handlers** registered with First=1 by overlays or security hooks. Crash's handler is re-registered at Init and checked with test faults.
10. **Stacks inside the span:** none today (pthread.cpp:685-690). The stack table, the `rsp` census and the stack-low guard cover future cases.
11. **Hot memory keeps today's gap.** `gpu_track_hot_every_batch` is costed in S5.

## Review responses

| Point | Resolution |
|---|---|
| Sync F1, F2, F3, F4, F6, F7, F9, F10 | Fixed in §3 and §5 as written |
| Sync F5 | Done with `VirtualQuery` under the AddrSpace mutex before the CAS, not with `Kernel::Memory` rights, to keep the lock order one-way and the handler lock-free |
| Sync F8 | M3 check added; recommitted ranges never go through `host_memory` until it passes; decommits logged |
| Red-zone 1, 2, 3, 6, 8-16 | Fixed |
| Red-zone 4 | Waiters yield; I use pause, `SwitchToThread` and `Sleep(1)` rather than WaitOnAddress, to keep ntdll's wait lock out of the handler |
| Red-zone 5 | Accepted. Re-frame of every red-zone function that stores is now required before default-on, instead of patching only what the detector names. The debugger idea is only an M0b measurement, because every exception would freeze the whole process. |
| Red-zone 7 | `-mno-red-zone` with a failing test (S0), without waiting for M1 |
| Perf 1, 2, 3, 5 | Gain restated as 0.3-0.9 ms plus the helper. Arming on the helper with a cap, hysteresis, open-ahead, waiting losers, the sparse safety look, card zero fill and summary bits are all added. M2 is now the first gate with the review's decision rule. |
| Perf 4 | M2 counters moved into `look` and `TakeEarlyWholeLook`, cools and the lap-2 split added. M4 is now multi-threaded with a GetWriteWatch thread. Citations updated (see the line-number note). |