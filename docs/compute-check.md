
# Design: first automatic check of translated compute programs against the interpreter

*(Note of 29/11: this is the design of 16/11. Its line numbers (R:4779 and so on), "step 1 scope: 7 programs" and the "Not verified by me" list are stale: the check that runs today covers far more (CHANGELOG 16/11, steps 1 to 9; the pass criteria are in `AGENTS.md`, "Safe running").)*

## 0. Sources, legend, what I checked

I only read files. Nothing was run, built, created or changed.

Short names used below:
- **R** = C:\Claude folder\Second-Son-Native\src\gpu\renderer.cpp
- **I** = C:\Claude folder\Second-Son-Native\src\gpu\gcn_interp.cpp (and gcn_interp.h)
- **T** = C:\Claude folder\Second-Son-Native\src\gpu\gcn_spirv.cpp (and gcn_spirv.h)
- **C** = C:\Claude folder\Second-Son-Native\src\core\runtime.h and config.cpp

**What I confirmed in the code** (line numbers as of today):
- **The interpreter, I.** The model has one lane:
  - EXEC is cut to 1 bit in `SetS` (I:217-225).
  - `SetV` writes nothing when the lane is off (I:274-278).
  - `s_endpgm` returns NoPosition unless a position was exported (I:913-915).
  - `s_barrier` does nothing (I:910).
  - MUBUF stores and atomics end in `return false` (I:848-850), which reports UnknownInstruction.
  - MIMG instructions only zero the vdata registers (I:961-968). DS and VINTRP are unknown instructions (I:969-970).
  - Data reads go straight to the game's pages through `Readable()` and `memcpy`: I:783-788 (SMRD), I:835-840 and I:858-881 (buffer loads), I:115 (`ReadElement`).
  - v_sin and v_cos use `std::sin` and `std::cos` on the raw operand (I:443-444).
- **The translator, T.**
  - Prologue (T:3642-3711): s0..s15 come from the push constants and EXEC is set to 1. The group ids go to `s[first_system_register..]`, one register for each enabled axis, in x, y, z order. v0..v2 hold LocalInvocationId.
  - Stores (T:2920-2997):
    - Each store is guarded by EXEC and by the `in_range` test of the buffer load path (T:2078-2088).
    - The word index is the byte offset >> 2, so stores are aligned down to a word.
    - dwordxN stores write N consecutive words.
    - Atomics return the old value when bit 14 (glc) is set (T:2992).
  - Lane-dependent rules:
    - VGPR writes are masked per thread (T:1166-1174).
    - With `wave_votes`, "some lane" branch decisions are made per subgroup (T:1199-1215).
    - `v_mbcnt` with a register mask returns `b`; with a constant mask it uses `LocalInvocationIndex & 63` (T:1394-1400, T:1431-1445).
    - `v_readfirstlane` returns the lane's own value (T:3019-3022).
  - v_mad and v_fma are emitted as OpFMul + OpFAdd with no NoContraction (T:1696-1702, T:1055).
  - `AnalyzeProgram` fills `uses` with one entry per MIMG site (T:385-409, T:485-496), and also sets `writes_memory`, `written_unknown` and `hash` (T:3833-3849).
- **The renderer, R.** Everything Study 2 described in the dispatch path checks out:
  - Dispatch: R:4779-5159. After `WrittenSet` (R:5079-5083) there is no early return. BeginRecording is at R:5084, EndScope at R:5087, the `copy_back` push at R:5107-5125 and the dispatch itself at R:5140-5150.
  - Flush is R:2056-2205. When nothing is recording, it only calls FinishAll (R:2058-2061). The copy-back program is appended at flush time (R:2079-2107).
  - The vertex check template is `CompareWithInterpreter` (R:2899-3018), called at R:3147-3149. Its option is `translator_check` (C runtime.h:93, config.cpp:318).
  - `CreateHostBuffer(..., cpu_reads=true)` returns HOST_CACHED memory (R:659-685).
  - The global store is host-visible, with STORAGE usage only (R:1222-1227).
  - `s.memory` and `s.host_memory` both have TRANSFER_SRC (R:1322-1323, R:1373-1374).
- **Program logs.** local\logs\tests\ssn.log lines 224-233 and 319-320 list the 7 step-1 candidates:
  - All have 0 textures, and none is marked "whose place is not known".
  - 4F62C46C, 929B8015 and 046E8C53 are 1 block (straight-line).
  - CFE61C5C has 6 blocks, BDB8B51B 27, D7FE6238 4 and 2BCE4AEE 8.
  - The instruction counts match Study 2.
  - The logs hold no dispatch traces, so the group counts are still unknown.
- **shadPS4.** It multiplies by 2π before sin and cos (shader_recompiler\backend\spirv\emit_spirv_floating_point.cpp:104-110), which confirms Study 1's v_sin/v_cos finding.
- **Build flags.** The build passes no /arch flag (CMakeLists.txt:29), so the interpreter's `a*b+c` is two roundings on the CPU. The card's driver may fuse them. I did not verify what the driver does.

**Not verified by me:**
- the instruction lists of the 9 candidates (I relied on Study 2's census);
- dispatch sizes, and whether the candidates are dispatched directly or indirectly;
- any CPU-time figure;
- how NVIDIA forms subgroups;
- whether the game sets TG_SIZE_EN or SCRATCH_EN;
- whether `Kernel::Memory::Find` is safe to call while game threads map memory (the vertex check already relies on this).

## 1. The idea in one paragraph

The check wraps the single real dispatch, the first time a program variant is dispatched. It never runs a dispatch a second time, because 826 of the 841 dumps use atomic appends. The steps:
1. Flush and wait, so that everything before the dispatch has run and been copied back.
2. Run the interpreter on the CPU over the sampled threads, before the dispatch is recorded.
   - Reads come from the game's pages, copied into a private "shadow" one 4 KiB page at a time on first touch. The shadow marks the words that were read.
   - Writes go only into a private overlay.
3. In the batch that contains the real dispatch, copy two things from `s.memory`, the memory the card actually reads:
   - before the dispatch: the shadow's pages and the words the interpreter wrote ("before");
   - after it: the same written words ("after").
4. Flush and wait again, then compare. This gives three answers:
   1. **Inputs.** The card's copy of every word the interpreter read must equal the shadow. Otherwise the comparison is inconclusive, and the dispatch read stale or changed memory. That is a finding about the memory sync in its own right.
   2. **Outputs.** Every word the interpreter wrote must match the card's "after": bit-exact, or within a tolerance for words that come from float arithmetic.
   3. **Copy back.** After the copy back, the game's pages must hold what the card wrote.

**Why this differs from Study 2's recipe.** Study 2 snapshots descriptor-derived ranges on the card and then runs the reference on that snapshot. This design lets the interpreter's own reads define the inputs:
- It needs no descriptor analysis, and pointer chains through extended user data or deeper tables are covered by construction.
- The copy from the card proves that the bytes were the same instead of assuming it.
- Its cost is one extra full wait before the dispatch.

## 2. Scope of step 1 (minimal viable)

**Programs.** A program is checked when all of these hold:
- `program.info.writes_memory` is set;
- `!program.info.resources.written_unknown`;
- `program.info.uses.empty()`, meaning no MIMG site at all (stricter than `textures.empty()`);
- `!setup.lockstep`;
- a probe run of the interpreter meets no instruction it lacks.

According to the two studies this leaves the 7 straight-line or small-branch programs: 046E8C53, 4F62C46C, 929B8015, CFE61C5C, BDB8B51B, D7FE6238 and 2BCE4AEE. A16FA93A is excluded by lockstep and 5B1E2375 by buffer_store_format_x.

**Features exercised:**
- the compute prologue (user data, group ids on `first_system_register`/`group_number_axes`, thread ids, EXEC);
- scalar loads, raw and formatted buffer loads, VALU float and integer arithmetic, compares and cmpx;
- branches, and loops in two of the programs;
- dword, x2, x3 and x4 stores, with the num_records range rule on both loads and stores.

**Why this is real value even with 7 programs (about 1%):**
- It builds the whole harness: gate, probe, snapshot, readback, compare and report. Every later step only adds instructions and comparison rules.
- Every compute program uses the same prologue, loads, VALU and stores, so these paths get checked here.
- It adds two memory-model checks nobody runs today:
  1. stale inputs in the card's copy (SyncMemory, TouchFrom, the one-frame-late deeper pointers described at R:1704-1710);
  2. writes that never come back to the game: interpreter writes outside the dispatch's copy_back ranges, and copy backs that do not deliver.
- At shutdown it prints a census of the instruction that blocks each unchecked program, which orders the next steps from real runs.
- It logs the dispatch sizes, which Study 2 could not verify and which step 2 needs.

## 3. Where it sits

```
Dispatch (R:4779) ... unchanged up to WrittenSet / the 'no descriptor set left' return (R:5079-5083)
  [new] ComputeCheck check; bool checking = Config::Get().compute_check &&
            WantComputeCheck(s, address, program, setup, key) &&       // gate + tries
            ProbeCompute(s, ...) &&                                      // group 0, live pages, no wait
            PrepareComputeCheck(s, ..., &check);                         // Flush(s) = wait 1; interpreter
        if (s.broken) return;
  if (!s.recording) BeginRecording(s);        // R:5084, unchanged
  EndScope(s);                                // R:5087, unchanged
  [new] if (checking) RecordCheckInputs(s, check);   // barrier, copies (inputs, before), barrier
  ... R:5088-5158 unchanged (consumer barrier, copy_back push, layouts, bind, vkCmdDispatch[Indirect], counters)
  [new] if (checking) { RecordCheckOutputs(s, check);  // barrier, copies (after), barrier to host
                        Flush(s);                      // wait 2: sync copies + ours + dispatch + its copy back
                        if (!s.broken) FinishComputeCheck(s, check); }
```

The new functions go in R right after `CompareWithInterpreter` (after R:3018):
- `struct ComputeCheck`
- `WantComputeCheck`, `ProbeCompute`, `PrepareComputeCheck`
- `RecordCheckInputs`, `RecordCheckOutputs`, `FinishComputeCheck`
- `DumpComputeCheck`

Everything they call is defined earlier in R: Flush (R:2056), BeginRecording (R:2266), CreateHostBuffer (R:661), CodeBytes (R:2521) and the DumpShader-style file writing (R:2846). `Mix` is only declared at R:3028, so either forward-declare it or key the tries map with `std::pair`.

## 4. Interpreter changes (I, step 1)

API added to gcn_interp.h (sketch):
```cpp
enum class RunStatus : u8 { ..., TooLarge };   // the run read more pages than the check can hold
struct ComputeMemory {                         // what a compute run sees; nothing reaches the game
    u64 low = 0, high = 0;                     // the card's range: memory_base, + memory_size
    size_t most_pages = 4096;                  // 16 MiB of inputs
    size_t most_written = 1 << 20;             // words written (as built in step 3)
    struct Page { u32 words[1024]; u64 read[16]; u32 reader[1024]; };  // reader: one thread, or kManyReaders
    std::map<u64, std::unique_ptr<Page>> pages;   // copied from the game's pages on first read
    struct Word { u32 value; u32 writer; u32 offset; Rounding rounding; };  // Exact, Rounded or Float (item 6)
    std::map<u64, Word> written;                  // the run's writes, by word address
    u32 cross_thread = 0; u64 cross_address = 0;  // a thread read what another wrote, wrote what another read,
                                                  // or wrote another value over another thread's
};
struct ComputeRun { u64 program; u32 user_data[16]; u32 threads[3];
                    u32 group_number_axes, first_system_register; u32 step_limit = 200000; };
RunReport RunComputeThread(const ComputeRun&, const u32 group[3], const u32 thread[3],
                           u32 writer, ComputeMemory&);
bool ReadComputeMemory(ComputeMemory&, u64 address, void* out, u32 bytes); // e.g. indirect group counts
```

Inside I:
1. **New Machine fields.** `ComputeMemory* memory`, `bool compute`, `u32 writer`, `u32 step_limit`, and the rounding state of each VGPR and SGPR (item 6).
2. **One read path.** A single `ReadData(m, address, out, bytes)` replaces the reads at I:783-788, I:835-840, I:858-866 and I:872-881. `ReadElement` (I:107) takes a byte pointer instead of an address.
   - When `m.memory == nullptr` it is today's path (`Readable` + memcpy). The vertex check is unchanged.
   - Otherwise it reads word by word:
     - the overlay first: a different writer counts as `cross_thread`;
     - else the shadow page, fetched on first touch with `Readable` + memcpy and only inside [low, high); outside that range it fails with BadMemory, while the card would clamp to the last word;
     - the word is marked read, and its `reader` set: the thread, or kManyReaders once a second thread reads it.
   - Too many pages gives TooLarge.
3. **`RunBufferStore`.** In `Run()`, MUBUF ops 28, 29, 31 and 30 (dword, x2, x3, x4; gcn_opcodes.h:793-796) go to a new `RunBufferStore` instead of `RunBufferLoad` (I:941-943). It follows T exactly:
   - the address is computed as at I:803-804, and the store is skipped when `!m.Active()`;
   - the in-range rule is the same as for loads (I:807-809, T:2078-2081): stride≠0 tests `index < count`, else `inside < count`;
   - writes go to `(address & ~3) + 4*i`, i < N, recording value, writer, `offset = (at - m.start) * 4` and the rounding of `vdata+i` raised by that of the address and of EXEC;
   - writing a word another thread read counts as `cross_thread`, and so does writing a different value over another thread's write (which one stays depends on the order);
   - more than `most_written` words gives TooLarge; a word outside [low, high) gives BadMemory.
   - As built (step 3), loads also skip a lane that is off (the card does not read for it, and the read would mark words as read), and a formatted load reads only its element's bytes.
4. **`RunComputeThread`.** Mirrors T:3642-3711:
   - copy the 16 user-data words into s0..s15;
   - write the group id of each enabled axis to `s[first_system_register + k]`, with k counting only enabled axes, x then y then z;
   - set v0..v2 to the thread's place and EXEC to 1;
   - fault on `Readable(program, 8)` like I:999;
   - `Run()` uses `m.step_limit` instead of `kStepLimit` (I:895).
5. **Compute-mode rules in `Run()`.**
   - `s_endpgm` returns Ok.
   - `s_barrier`, MIMG and EXP return UnknownInstruction until their steps exist. This stops the probe from accepting a program the sequential one-thread run would get wrong.
6. **Rounding, three states per register** (as built in step 3; the first sketch had one "derived" bit). One bit could not tell a float, which may differ in its last bits, from an integer computed from floats: compared as floats, small integers are denormals, so every difference in them would pass the tolerance (an index or a sort key from `u32(x * n)`, for one).
   - **Exact:** raw data and exact integer math on it. **Rounded:** an integer computed from a value that is not exact, or written under a mask that is not. **Float:** a float result.
   - `SourceRounding` works out, before each instruction, the state of what it writes: moves and selects (v_mov, v_cndmask, s_mov, s_cselect) pass on the largest state of what they move; anything else computed from a value that is not exact is Rounded; a deciding mask (EXEC for every vector instruction, the v_cndmask mask) turns an exact result Rounded. Every register write (`SetS`, `SetV`) takes it.
   - Float results raise it to Float where they are computed (`SetF`, used by every float case of RunVop1, RunVop2 and RunVop3).
   - Loads give Exact, Rounded when their address is not exact, Float when the format converts (number formats 0-3 and 6, 16-bit float).
   - Compares follow the integer rule: exact inputs give an exact mask.
   - Not followed: SCC and branches. A difference that comes from a branch decided by rounding shows up as an exact one.

   It marks words whose value depends on rounding (see §8).

## 5. Renderer and config changes (step 1)

**Options in C**, next to `translator_check`:
- `compute_check` (bool, false): compare compute programs with the interpreter at their first dispatches.
- `compute_check_threads` (u32, 16384): the most threads interpreted per check.
- `compute_check_program` (u64 parsed by `ParseU64`, so "0x..." works; 0 = all): only the program with this OrbShdr hash, as the log prints it.

**State (R:232-554).** Next to the translator_check fields (R:417-422):
- `VkBuffer check_buffer; u8* check_data;`, 64 MiB. Inputs take at most 16 MiB; "before" and "after" at most 24 MiB each.
- `std::map<u64, u8> check_tries`, keyed by (hash, or address when hash is 0, + variant key); the value counts attempts, or marks "unsupported".
- `std::map<u32, std::pair<u32, u32>> check_missing`: instruction class → (programs, example word).
- Totals: checked, agreed, differed, differed_derived_only, inputs_differed, copy_back_lost, outside_copy_back, inconclusive; threads, words compared, worst float difference, time.

**Init.** In the block at R:1262-1273, when `compute_check` is on, make the buffer with `CreateHostBuffer(s, 64 MiB, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &s.check_buffer, &data, true)` and log one line.

**`WantComputeCheck`.** Applies the gate of §2 and the tries:
- an unsupported program is never retried;
- compared means done;
- "nothing written", inputs differed, or inconclusive: up to 4 attempts per variant.

It also requires `s.check_buffer` to exist.

**`ProbeCompute`.** Runs once per program, before any wait:
- runs all threads of group 0 through `RunComputeThread` with a throwaway `ComputeMemory` on the live pages, step limit 20,000;
- UnknownInstruction marks the program unsupported and logs once with the word and offset; the census counts it by format + op;
- other failures fall through to the real check, which reports them.

Reading live pages here is harmless because the run only reads.

**`PrepareComputeCheck`.**
1. `Flush(s)` with reason 0, so it always waits.
2. Fill a `ComputeRun` from `user_data` (R:4808) and `setup` (R:4831). Get the group counts from the packet, or for an indirect dispatch through `ReadComputeMemory(indirect_args, 12)`, so the counts are verified like any other input.
3. Interpret the sampled groups (§9) into a fresh `ComputeMemory` with low/high = `s.memory_base`, `+ s.memory_size`.
4. Give up and log when:
   - any thread fails (UnknownInstruction also marks the program unsupported);
   - `cross_thread != 0`;
   - nothing was written (the attempt is counted).
5. Build the copy lists:
   - `inputs`: one region per run of consecutive shadow pages;
   - `outputs`: one region per run of written words, merging gaps of 64 bytes or less.

   If the sizes exceed the buffer, log the sizes and skip.
6. Build the `copied_back` ranges from `written_buffers`. Put the 8 lines at R:5113-5124 into a small helper used by both Dispatch and the check, so the two stay identical.
7. Read RSRC2 (`sh[Pm4::kShComputeRsrc1 + 1]`) and log once per program if bit 10 (TG_SIZE_EN) or bit 0 (SCRATCH_EN) is set: neither side provides those registers.

**`RecordCheckInputs`**, recorded after `EndScope` (R:5087):
1. A memory barrier from TRANSFER|COMPUTE (TRANSFER_WRITE|SHADER_WRITE) to TRANSFER|COMPUTE (TRANSFER_READ|SHADER_READ|SHADER_WRITE). It covers the `batch.sync` copies submitted in front of this batch (R:2146, R:2185), since a barrier's first scope is everything earlier in submission order.
2. `vkCmdCopyBuffer(s.memory → check_buffer)` for `inputs` and for `outputs` ("before").
3. An execution-only barrier from TRANSFER to COMPUTE_SHADER, so the dispatch's writes come after the reads.

**`RecordCheckOutputs`**, recorded after R:5150:
1. A barrier from COMPUTE (SHADER_WRITE) to TRANSFER (TRANSFER_READ).
2. Copy `outputs` ("after").
3. A barrier from TRANSFER (TRANSFER_WRITE) to HOST (HOST_READ).

The batch's own copy-back program is appended later by Flush (R:2079-2107), so it is untouched.

**`FinishComputeCheck`**, after the second `Flush(s)`, which waits and runs FinishAll, so the copy back is complete. It compares (§8), reports (§10) and updates the totals. The totals line goes into `LogReport` next to R:5486-5490.

## 6. Inputs

**What counts as input.** Exactly the words the sampled threads read:
- scalar loads, including descriptor tables in user data, the EUD and deeper tables;
- buffer loads;
- the indirect group counts.

Words a thread reads after a write come from the overlay and are not inputs.

**Verification.** For every read-marked word, the card's copy taken right before the dispatch must equal the shadow.
- The shadow is consistent across threads even while the game writes, because each page is copied once.
- A difference means one of two things: the card's copy was stale (a quiet, untouched page, a deeper pointer, or a GPU write that never came back to the pages), or the game wrote the word between the shadow and the batch's SyncMemory. Both make the comparison inconclusive and are reported (WARN), with the first address and both values.
- It also covers the descriptors, which `ReadResources` takes from the pages on the CPU (T:3851-3910).
- With `gpu_mirror=0`, `s.memory` is the game's pages and the same logic holds.

## 7. Outputs

The overlay is the list of the words to read back:
- **"before"** (the card, before the dispatch) and **"after"** (the card, after it) are taken for exactly those words, coalesced.
- **The game's pages** are read directly after the second Flush.

The interpreter runs before recording, so its write set is known when the copies are recorded. No line bytes are needed, so `written_lines` stays without TRANSFER_SRC.

## 8. Comparison rules

For each overlay word (address a, expected e, rounding r, writer, store offset), with c = after[a] and b = before[a]:

1. **Agree** if e == c bit for bit.
2. **Else if r is Float:**
   - agree if both are NaN, or if |F(e) − F(c)| ≤ 1e-3·max(1, |F(e)|), which is the vertex check's rule (R:2992-3009);
   - track the worst relative difference;
   - otherwise it is a mismatch classed "derived from rounded values". It is still a difference, but triage starts from rounding.
3. **Else if r is Rounded:** a mismatch classed "derived from rounded values" (no tolerance: the word is an integer).
4. **Else** it is a mismatch: raw data and exact integer math must be bit-exact.
5. **Subclass:**
   - c == b: the card did not write the word (a dropped store, range check or exec);
   - otherwise: the card wrote another value.
6. **Writes outside the copy back.** Any overlay word outside every `copied_back` range is reported: the card writes it, but nothing ever copies it back to the game.
7. **Copy-back delivery.** For every word with c ≠ b, the game's page after the copy back must equal c. Otherwise copy_back_lost.

**Stray writes** (the card changed a word the interpreter did not write) are only visible inside coalescing gaps in step 1. Full stray detection is step 1b.

## 9. Sampling

- **Threads.** If total threads ≤ `compute_check_threads`, run all groups. Otherwise run group 0, then the last group (it exercises the bounds-check and partial paths), then groups 1, 2, ... in linear order, x fastest, up to the cap.
- **Per-thread step limit.** 200,000 in compute mode (the probe uses 20,000).
- **Per-check budget.** About 50M steps, checked between groups. When it runs out, no more groups start and the groups already done are compared. A thread that hits its own limit makes the whole check inconclusive; partial writes are never compared.
- **Order.** Threads run one at a time, group-major. That is valid only without communication between threads, which is why `cross_thread` makes the check inconclusive.
- **Counts.** Log `sampled/total` groups and threads. "All groups" matters later for atomics and strays.

## 10. Reporting

**Log lines**, channel `gpu.render`, prefix "compute check:":
- **On (INFO, once):** "compute check on: compute programs are compared with the interpreter at their first dispatches (at most %u threads each, 64 MiB for the copies)".
- **Unsupported (INFO, once per program):** "program %#llx (%08X) not compared: the interpreter lacks instruction %08x (%s) at +%#x".
- **Agree (INFO, one per check):** "program %#llx (%08X) agrees with the interpreter: %u of %u groups, %u threads, %zu words written (%zu derived from rounding, largest difference %.2g), %zu words read, %.0f ms".
- **Differ (WARN):** "program ... differs from the interpreter in %u of %zu words written (%u not written by the card, %u derived from rounding); first at %#llx (buffer %u, element %u, word %u): interpreter %08x (%g), card %08x (%g), before %08x; thread %u,%u,%u of group %u,%u,%u, store at +%#x".
  - When `setup.wave_votes` is on and the program has branches, append "subgroup votes on: retry with --gpu_wave_votes=0 to tell the one-lane model from a translation error".
  - Up to 8 further lines like the first.
- **Inputs (WARN):** "program ... not compared: %u of the %zu words it read differ between the game's pages and the card's copy (first at %#llx: pages %08x, card %08x)".
- **Copy back (WARN):** "%u words the card wrote are not in the game's pages after the copy back (first at ...)" and "writes %u words outside the buffers copied back to the game (first at ...)".
- **Inconclusive (INFO):** cross-thread data, step limit or budget, read outside the card's memory, too large (with sizes).

**Dump.** On any difference or input mismatch, write `local\captures\compute-check\cs_<address>_<HASH>.txt` with:
- setup, user data, group counts, sampled groups, wave_votes;
- every mismatching word (address, buffer/element/word, interpreter, card, before, rounding, writer group and thread, store offset), capped at 10,000 lines;
- the input differences.

Give it the same address as `DumpCode` (R:2863-2885) so `tools\gcndis.py` can disassemble the store offsets. The folder is under local\, as AGENTS rule 2 requires for game-derived data.

**Totals in LogReport:** "compute check: %u programs compared over %llu threads: %u agree, %u differ (%u only in values derived from rounding), %u had different inputs on the card, %u lost writes; %u not checkable (blocking instructions: MUBUF 50 ×N, VOP1 2 ×M, ...); largest float difference %.2g; %.0f ms in all".

## 11. Cost

**Off:**
- One `Config::Get().compute_check` test per dispatch (`Get` returns a static, config.cpp:454).
- No Vulkan object, no allocation.
- In the interpreter, one null test per data read; the interpreter only runs under translator_check or gpu_trace_buffers.

**On, once per compared variant:**
- **Probe:** one group, only the first time a program is seen. Unsupported programs cost only this, with no wait.
- **Two full queue drains:**
  1. The first waits for all recorded work and batches sent ahead, plus FinishAll and CopyBack.
  2. The second waits for the check batch.
- **Interpreter time.** Not measured. My estimate is roughly 20-60 ns per step plus map lookups, so about 0.1-0.5 s for 16K threads of about 200 instructions; the budget caps the worst case.
- **PCIe copies:** pages read plus twice the words written, usually KB to MB.
- **Memory:** 64 MiB host-cached RAM once, plus a shadow of at most about 34 MB and the overlay.
- **Where it runs:** on the walking thread, under `Gpu::State::lock` (gnm_gpu.cpp:53, 479, 505). There is one hitch per compared program, comparable to the vertex check (CHANGELOG line 535).
- **How often:** at most 4 attempts per variant. Log the time split (probe, wait 1, interpreter, wait 2, compare) so the cost is measured, not guessed.

## 12. Risk: how the game's state stays untouched

- **The real dispatch is recorded unchanged**, with the same pipeline, push constants, sets, consumer barrier and `copy_back` push (R:5088-5158). It runs once, so there is no double append.
- **The interpreter cannot write game memory.** Reads are memcpy into the shadow and writes go to a std::map. Today's interpreter already writes nothing (I:813-850).
- **The extra GPU commands** only read `s.memory` into a private buffer, plus barriers. Flags, line bytes, the GDS and the copy back are not touched.
- **The extra Flushes are ordinary reason-0 waits**, like the Flushes already inside Dispatch (R:4860, R:5058, R:5067). They change timing only:
  - labels are delivered earlier (late writes settled), the conservative direction;
  - the checked dispatch is serialized against its neighbours, so a missing-barrier race (like E902349D→03E4B72E) cannot show up while it is being checked.
- **Residual risks:**
  - reading pages while a game thread unmaps them (the same exposure as the vertex check and ReadResources);
  - the watchdog (`timeout_seconds`) firing on a long check, which the budget bounds;
  - `s.broken` after a Flush, which abandons the check.

## 13. What agreement does not prove (blind spots)

1. **Anything both sides model the same wrong way:**
   - v_sin and v_cos without ×2π (I:443-444, T:1549-1550; 298 of 582 compute programs per Study 1);
   - legacy multiply/min/max treated as plain ones (from my ISA knowledge, not verified);
   - range checks per element rather than per component;
   - TG_SIZE and scratch registers;
   - one lane instead of a wave of 64.
2. **The one-lane model versus votes.** With `wave_votes`, a card thread whose lane is off still executes the scalar instructions of regions its subgroup enters; the interpreter's lane skips them. Straight-line programs (3 of the 7) are immune. The triage is to retry with `--gpu_wave_votes=0`.
3. **Float rounding that cascades into integers or branches** (FMA contraction, transcendentals) shows up as differences classed "derived from rounding".
4. **Only the sampled threads and the words they write** are compared.

## 14. Implementation plan for step 1 (each step testable on its own)

**Status, 16/11/2026: all nine steps done** (commits 7a323da, 7762f05, 00e9f8b, bd1af2a, adf72e2, 5376dd9, b3e5bf5, 76c03ea, then the docs).
- Save 06: the 7 candidates agree (about 200,000 words written by 24,704 threads, largest float difference 4.7e-07), the card read the same inputs, and nothing was lost in the copy back. The same with `--gpu_mirror=0`; zero validation-layer messages.
- The dispatch sizes Study 2 could not verify: all 7 are direct, with groups of 64 threads; 4F62C46C, CFE61C5C and BDB8B51B run 1 group, D7FE6238 3, 046E8C53 14, 929B8015 and 2BCE4AEE 183. Every group fits under the thread cap, so all groups are compared.
- The census puts v_readfirstlane_b32 (VOP1 2) first and buffer_atomic_add (MUBUF 50) a close second, not the other way round as Study 1 expected. It counts the first instruction each program lacks.
- Changes to this plan on the way: rounding has three states instead of one bit (§4 item 6); a lane that is off reads nothing; a formatted load reads only its element's bytes; the mutation test swapped the words of buffer_store_dwordx3, since no candidate stores dwordx2 (caught in exactly the 4 programs that use it, at the right offsets).

1. **Interpreter: one read path.** Add the `ReadData` refactor and `ReadElement(const u8*)`, with no behavior change and `memory == nullptr`. Test: `--gpu_view=1 --translator_check=1` gives the same "N programs ... agree" as the last run on the same save, with 0 differences.
2. **Interpreter: compute entry.** Add `ComputeMemory` (shadow, overlay, bounds, page cap, cross-thread), `RunComputeThread` and the prologue, `s_endpgm` Ok, barrier/MIMG/EXP as unknown in compute mode, and the step-limit field. Test: a new `src\tests\gcn_interp_test.cpp`, built with `tools\check.ps1 -Exe`, with a stand-in `Kernel::Memory::Find` like the other tests. Hand-assembled words check the registers after the prologue (s0..s15, group ids with axes 0b101 at `first_system_register`, v0..v2, EXEC) and that s_endpgm returns Ok.
3. **Interpreter: stores and the derived bit** (done: the bit became three rounding states, item 6 of §4). Add `RunBufferStore` (x1..x4) and the derived bit. Test with the same unit test:
   - in-range and out-of-range stores, strided and raw;
   - exec off after a false v_cmpx;
   - a dwordx3 that crosses a page;
   - a float result marked derived and an integer one not;
   - a cross-thread read counted.
4. **Renderer: options, State, Init, totals.** Test: with the option off, the log has no new lines and nothing is allocated; with it on, the "compute check on" line appears.
5. **Renderer: gate, probe and census (no waits yet).** Test: the shutdown census lists the blocking instructions, with buffer_atomic_add expected on top per Study 1. The 7 candidates show as runnable, and frame times are unchanged apart from the logged probe time.
6. **Renderer: `PrepareComputeCheck` without the GPU copies.** Wait 1, interpreter, copy lists, copy-back coverage, RSRC2 note; log the sizes only. Test: per program, the log shows groups (direct or indirect), threads, steps, pages read, words written and ms. This settles Study 2's unverified dispatch sizes.
7. **Renderer: input copies, wait 2 and input verification only.** Test: "inputs agree" for the candidates and zero messages with `--vk_validation=1`; run once more with `--gpu_mirror=0`.
8. **Renderer: output copies, comparison, copy-back delivery, report and dump.** Test: the 7 candidates are compared. Then a mutation test: in a scratch build, temporarily swap the two words of the dwordx2 store in `EmitBufferStore` (T:2938-2958) or drop the store range check. Confirm the check reports the right store offset, then revert.
9. **Docs.** Update README (state, option, "Next step" item 2), CHANGELOG (dated entry with the census and the results), and AGENTS "Safe running": add `--compute_check=1` to the translator-change run.

## 15. Growth steps (after step 1)

**Status, 16/11/2026.** Done, in a different order than below: v_readfirstlane and v_mbcnt (from item 3), then the atomics of item 2.
- Atomics run as read-modify-writes of the overlay; glc returns are Ordered, a fourth rounding state above Float. Atomics of several threads on one word are no conflict; a plain read or write of it by another thread is.
- Comparison: an atomic word's final value is compared like any word, and Ordered stores as sets per (store instruction, word of the store), both only when all groups ran. Left out, since they have no single answer: a swap's word, an atomic fed by an Ordered operand, a store under a mask or a branch decided by an Ordered value (`decided_by_order`), a store whose instruction had an Ordered place fall outside its buffer (`cut_by_order`: limited places), and an Ordered store whose value is itself Ordered.
- Control dependence (§4 item 6 said "not followed"): SCC has its own rounding, and a conditional branch raises `Machine::control`, which every later result takes. `s_and_saveexec`'s copy keeps the old EXEC's rounding.
- Finding: the translator let the driver fuse v_mad/v_mac/v_madak/v_madmk into FMAs (§0: no NoContraction), while the PS4 rounds the product first. Chaotic float code (the particles' random numbers, `fract(c * (x + 3)^2)` repeated) magnified the last-bit difference. Fixed with NoContraction; v_fma_f32 became GLSL.std.450 Fma. Save 06: 112 programs compared, 92 agree (68 before the fix).
- The rest of the differences were particle emitters whose emission is decided by float math through random-number generators (v_rsq and the like: precision differs between the PS4, the card and the CPU). Words now carry `decided_by_rounding` (mask or branch not exact); those differences, and float values compared as sets, are classed as rounding. Since then every program that differs on save 06 does so only in rounding-dependent values.
- Also done since: v_cmp_class_f32, v_mad_u64_u32 (VOP3b), v_readlane/v_writelane (item 4); ds_append/ds_consume on a copy of the global store, final counters compared (item 3); stray writes from whole written buffers when all groups ran, up to 8 MiB (item 1, first half); buffer_store_format_* with disjoint parts of a word from several threads allowed (item 1, second half); the group's shared memory, reads and writes only, threads run one after another, cross-thread use counted (item 5 without barriers).
- Save 06 after all of it: 161 programs compared, 127 agree, 34 differ only in rounding-dependent values, 0 inconclusive; no program that passes the gate lacks an instruction. Still out: textures (item 6), the lockstep program, and, in other scenes, barriers and the shared memory's atomics.

Coverage numbers are Study 1's cumulative counts out of 582 distinct programs, in its order.

1. **Step 1b: stray writes and formatted stores.**
   - When all groups were interpreted, add "before" and "after" for the whole `written_buffers` ranges (capped) and report words the card changed that the interpreter did not write.
   - Add `buffer_store_format_*` following `EmitFormattedStore` (T:2828-2915). This adds 5B1E2375.
2. **Atomics, compared without order (221), then `v_readfirstlane` (354).**
   - Atomics work on the overlay as read-modify-write; glc returns the old value. Add an "order-dependent" bit propagated like the derived bit and set by glc returns.
   - Comparison:
     - stores with any order-dependent operand are compared per store instruction, as multisets of payloads at the same address set;
     - counters and umin/umax words are compared as exact final values, and only when all groups were interpreted (which needs the sizes measured in plan step 6).
   - `v_readfirstlane` follows T:3019-3022 (the lane's own value).
3. **`v_cmp_class`, `v_mbcnt` and `ds_append`/`ds_consume` (495).**
   - `v_mbcnt` follows T:1431-1445: a register mask returns `b`; a constant mask counts with lane = flat index & 63.
   - `ds_append`/`ds_consume` work on a private copy of `s.global_store`, taken after wait 1. The address is `(M0 >> 16) + offset` (T:2660). Compare the final counters after wait 2. CHANGELOG line 447 names these instructions as suspects with no automatic check.
4. **`v_readlane`/`v_writelane` (533), then `v_mad_u64_u32` (559) and `v_min3_i32` (569).**
   - `v_readlane`/`v_writelane` use per-thread (register, lane) slots, like T:2579-2600.
   - `v_mad_u64_u32` needs `RunVop3` to decode VOP3b properly: SDST in w0[14:8], no abs or clamp (I:463-464); T already does this at T:1600-1624.
5. **LDS and barriers (567, plus the 2 barrier programs once images exist).**
   - All Machines of a group are kept and scheduled cooperatively: each runs until s_barrier or its end, and all are released together.
   - One LDS array per group (`shared_words`, or 8192 when it is 0) with T's clamp (T:2616-2617).
6. **Images (13 programs).**
   - `image_load`: copy the bound picture into the check buffer before the dispatch (GENERAL layout is a legal copy source) and decode the texels on the CPU.
   - `image_store`: read back the written picture after the dispatch.
   - Fix the MIMG stub so it does not clobber vdata on stores.
   - Filtered sampling stays out (it cannot be compared bit for bit).
   - The auto-exposure program 0x10edad7200 (images, LDS, barriers, 64-bit math) is the main suspect of the banding (CHANGELOG 16/11) and the natural first target of steps 5-6.
7. **Waves.** An N-lane wave interpreter with `v[256][N]`, 64-bit EXEC/VCC, mask compares, and scalar ops and branches decided once per wave.
   - With N=32 plus "any" votes it reproduces the card's translation with `wave_votes`. This assumes NVIDIA builds subgroups from consecutive invocations.
   - With N=64 it is the PS4's wave: a fidelity reference for `wave_votes`, `lockstep` (A16FA93A), `readfirstlane`, `mbcnt` and `ds_append` per wave.
8. **Triage tools.**
   - When the inputs differ, re-run the interpreter on the card's pages (already copied) instead of giving up.
   - A replay file (code, setup, the verified input pages) plus a one-thread instruction trace, for offline debugging with the unit-test program.

## 16. Independent fixes the studies found (not part of the check)

1. **v_sin and v_cos ×2π, on both sides** (I:443-444 and T:1549-1550; the VOP3 forms reach the same code). Fix this before trusting compute results that depend on sin or cos: the check cannot see it.
2. **`tools\gcndis.py` VOP2 ops 32 and 33** always carry a literal. The disassembler needs this fix before using it to read store offsets from the dumps.

## 17. Assumptions (marked)

- NVIDIA subgroups are 32 consecutive invocations (steps 7 and 15.7).
- A fence wait plus the TRANSFER→HOST barrier makes the copies visible to the CPU. The memory is HOST_COHERENT (R:675-677).
- The 7 candidates use no instruction other than those listed. This comes from Study 2's census; I did not decode the .bin files myself.
- The cost figures in §11 are estimates; plan step 6 measures them.
- The 1e-3 tolerance is inherited from the vertex check and should be tuned from the logged worst differences.
