# Milestone 1 contract

Technical agreement between the parts of the program for milestone 1: load the game and run its start-up until the first GPU command submission. The owner-facing description is `docs/PROJECT.md`; this file is for whoever writes the code. (Note of 29/11: this is the contract of 14/11. Section 5 now has a fourth step in the linker; sections 7 and 8 ("Do not run `git`. Do not open windows.", the package and owner tables) were instructions for the M1 helpers of 14/11, not rules for today (see `AGENTS.md`); and section 1 lacks the window, `WatchProgress` and the replay path that `main.cpp` has now.)

## 1. What runs

`ssn.exe` (console, no window):

1. `Config::Load`, `Log::Init`.
2. `AddrSpace::Init` reserves the three guest areas (first allocation of the process).
3. `Tls::Init`, `Thunks::Init`, `Hle::Finalize`, `Crash::Install`.
4. `Linker::LoadGame`: reads `eboot.bin` and the shipped libraries it needs (`sce_module\libc.prx`, `sce_module\libSceFios2.prx`; the update's copy wins over the base game's), maps them, binds imports, relocates, rewrites thread-pointer loads, protects pages.
5. The main thread becomes a guest thread (`GuestThread::AdoptCurrent`), the watchdog starts.
6. `Linker::RunGame`: start routine of each library in dependency order, then the executable's entry point.
7. The run ends through `Runtime::Shutdown` (game exit, watchdog, crash, or the first GPU submit when `stop_at_first_gpu_submit` is set), which logs the summary of missing imports.

## 2. Address map

| Area | Range | Use |
|---|---|---|
| image | `0x8'0000'0000` + 4 GB | `eboot.bin` at the start; each further module at the next 16 MiB boundary |
| runtime | `0x9'0000'0000` + 4 GB | import stubs, thread-local blocks, placeholder objects |
| arena | `0x10'0000'0000` + 256 GB | everything the game allocates through kernel functions |

Game pointers are host pointers. PS4 page = 16 KiB. Everything stays below 2^40.

## 3. Calling convention, stacks, exceptions

- Game code uses the System V AMD64 convention. Functions the game calls are declared `PS4_ABI`; pointers into the game are `PS4_ABI` function pointers. The compiler does the conversion.
- Game code runs on the Windows stack of its thread. No stack switching in milestone 1. If the game asks for a thread on a stack it allocated itself, log it and use a Windows stack of the same size.
- System V leaf functions use the 128 bytes below `rsp` (red zone). Windows overwrites that area when it delivers an exception on the thread. Therefore nothing in this program may rely on a hardware exception that is caught and resumed on a guest thread. An access violation in game code is fatal and is reported by `Crash`.
- C++ exceptions never cross game frames.

## 4. Thread-local storage

Described in `src/core/tls.h`. Summary: `mov reg, fs:[0]` (bytes `64 48|4C 8B modrm 25 00 00 00 00`) becomes the same instruction with prefix `65` and displacement `0x1480 + 8 * slot` (the thread's Windows TLS slot array in the TEB). The slot holds the thread pointer `tp`; `tp[0] == tp`. Module blocks sit below `tp` (variant II). Relocation `TPOFF64` = `symbol value + addend - StaticOffset(module)`; `DTPMOD64` = the module's TLS index; `DTPOFF64` = `symbol value + addend`. `__tls_get_addr` resolves `{module index, offset}` through `Tls::GetAddr`.

## 5. Imports

A symbol is `NID#library#module`. Binding order for an imported symbol:

1. an export with the same NID in another loaded game module (the game's own `libc.prx`, `libSceFios2.prx`, or the executable);
2. a registered `Hle` export (exact library match first, then any library with that NID);
3. (added after this contract was written: any game module that exports the NID under another library name; the linker logs `bound to ..., which exports it under another library name`, `Resolve` in `src\core\linker.cpp`; it comes before the stub)
4. otherwise a stub from `Thunks`: functions get a stub that counts the call, logs the first one with its integer arguments and returns 0; objects get zero-filled placeholder memory.

Weak imports follow the same order. The summary of stubs that were actually called is the work list for the next round.

## 6. Services (headers are the contract; do not change them without the integrator)

| Header | Service | Owner |
|---|---|---|
| `base/types.h`, `base/log.h` | types, `PS4_ABI`, logging | core |
| `hle/hle.h` | export registry, NID lookup, names dictionary | core |
| `loader/module_image.h` | parsed program file, `ComputeNid` | loader |
| `core/addrspace.h` | guest address space | memory |
| `core/tls.h`, `core/guest_thread.h` | thread-local blocks, guest threads | core |
| `core/modules.h` | loaded modules | core |
| `core/runtime.h` | config, linker, stubs, crash report, shutdown, watchdog | core |
| `kernel/errors.h` | PS4 error numbers | core |

## 7. Packages

Each package owns its files; nobody edits another package's files. Shared needs go to the integrator as a note.

| Package | Files | PS4 functions it implements |
|---|---|---|
| core | `src/main.cpp`, `src/base/*.cpp`, `src/hle/hle.cpp`, `src/core/{linker,tls,guest_thread,modules,thunks,crash,runtime,config}.cpp` | `__tls_get_addr` |
| loader | `src/loader/*` | none |
| memory | `src/core/addrspace.cpp`, `src/kernel/memory.cpp` | direct / flexible memory, `mmap` family, virtual query, protect, reserve |
| threads | `src/kernel/pthread.cpp`, `src/kernel/sync.cpp` | `scePthread*`, `pthread_*`, semaphores, event flags, event queues, sleep / yield, `__error` |
| files-time | `src/kernel/vfs.{h,cpp}`, `src/kernel/fs.cpp`, `src/kernel/time.cpp` | file and directory calls, path mapping, clocks, `sceRtc*` |
| kernel-misc | `src/kernel/module.cpp`, `src/kernel/misc.cpp` | module queries and loading, process parameters, the rest of `libkernel` |
| syslibs | `src/libs/*.cpp` except graphics | user service, system service, pad, audio, NP, save data, dialogs, PlayGo and the other non-kernel libraries: first-pass behaviour for start-up |
| graphics-shim | `src/libs/gnm.cpp`, `src/libs/videoout.cpp` | `sceGnm*`, `sceVideoOut*`: enough for start-up; reports the first submit |

The exact list of imported functions, with names, is in `local/analysis/census.md` (generated by `tools/selfdump.py`).

## 8. Rules for implementers

1. Authorship rule of `AGENTS.md`: learn facts from references, write the code yourself.
2. Every implemented function logs at `Debug` level on entry when that is cheap, and logs at `Warn` the cases it does not handle. Never fail silently.
3. A function that is called by the game but only partly implemented says so in a comment and in the log, once.
4. Structures whose layout the PS4 dictates carry `static_assert(sizeof(...))` and offset asserts.
5. The game may only write under `Config::Get().user_dir`. Game folders are read-only.
6. Check your files with `tools\check.ps1`; unit tests go to `src/tests/` (not part of `ssn.exe`) and build into `out\<package>\`.
7. Do not run `git`. Do not open windows. Run `ssn.exe` only with `--timeout_seconds`.
