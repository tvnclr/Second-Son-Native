# What is kept on disk: local\ and out\

Every first-level item of `local\`, `local\captures`, `local\cache` and `local\handoff`, and `out\`, has a row here: who writes it, what for, and its class (disk clean-up, task 3, 10/12/2026). `.\tools\housekeeping.ps1` reads this table and reports on each row; an item that no row matches is reported as UNREGISTERED. Nothing is deleted: what leaves goes to `local\quarantine` (see the classes), and the quarantine is emptied only on the owner's order.

## Classes

| Class | Meaning |
|---|---|
| OWNER | The owner's. Never leaves by itself. In the backup (`tools\backup-local.ps1`). |
| PERMANENT | The project's, cannot be made again. Never leaves by itself. In the backup. |
| MANAGED | Has a rule of its own (the port, `tools\cache-retire.ps1`, the quarantine). |
| TEST-HOME | Made again by the test scripts. Does not leave, not in the backup. |
| SCRATCH | Draft. An item leaves for the quarantine after 14 days without a change (a folder: the date of its newest file). "Leaves as": `item` = the matched item as a whole; `each inside` = each item directly inside the folder. An item of `local\captures` or `local\logs` that holds an F8 mark (`moment-*`) stays (marks of test runs elsewhere, in `out\` or `local\handoff\work`, are not the owner's). |
| UNKNOWN | Its function is not proven, or a script or the port reads it as input. Never leaves. A question to the owner. |

`local\handoff\work` (the owner's rule, task 4, 10/12/2026) holds drafts and the evidence that answers, maps, task sheets and skills cite. An item another file names stays; the rest leaves after 14 days without a change. Named means: its name is found in a text file of the project (outside `local\`, `out\`, `build\`, `third_party\` and the `.git`, `bin`, `obj`, `node_modules` folders), of `local\handoff` outside `work\`, of the places outside the project listed in `local\housekeeping.json` (the skills, the memory, the Desktop files), or of an item of `work\` that stays (again until the list stops changing; a `.log` file inside `work\` does not count as one that names: Codex's run logs list the whole folder; the owner's correction, 10/12/2026). A name of letters only (`review`, `skills`, `secundario`) counts only as a path, `work\<name>`. A binary file (a NUL in its first 4 KiB) is not read. When the search cannot run whole (a place missing, a file that cannot be read), nothing of `local\handoff\work` leaves in that run and the report says so.

Worktrees of the git repository (`git worktree list`; `out\clean` today) never leave; they are only shown in the report.

## The rows

How the report reads it: for each item, the FIRST row whose path matches (a `*` matches any characters) and whose kind fits (`dir`, `file` or `any`) decides. Specific rows come before general ones.

<!-- registry:start -->
| Path | Kind | Class | Leaves as | Written by | What for |
|---|---|---|---|---|---|
| `local\captures\moment-*` | any | OWNER | | the port (F8 with `moment_report`) | the owner's F8 marks: state, draws, pictures, saves, sound |
| `local\captures\replay-kept` | dir | OWNER | | by hand (copies of `replay-moments`) | the owner's F8 recordings kept for good |
| `local\captures\owner-videos` | dir | OWNER | | by hand | the owner's videos of the PS4 and the port |
| `local\captures\replay` | dir | PERMANENT | | `local\tools\record-all.ps1` (the port, `replay_at`) | the four recordings of `tools\replay.ps1 -Check` |
| `local\captures\replay-moments` | dir | MANAGED | | the port (`moment_replay`) | an F8 mark's 8 whole frames; the port keeps the newest and those of the last 3 days |
| `local\captures\reference` | dir | PERMANENT | | `tools\pictures.ps1 -Accept` | the kept pictures `tools\pictures.ps1` compares against (read as input) |
| `local\captures\spirv-override` | dir | PERMANENT | | by hand | `cs_<address>.spv` the port reads instead of translating (`gpu_spirv_override`; read as input) |
| `local\captures\refused-packs` | dir | SCRATCH | item | the port (`scan_translate` census) | code of the programs the translator refuses; `tools\gcndis.py` reads it |
| `local\captures\shaders` | dir | SCRATCH | item | the port (shader census, `gnm_census.h`) | the game's shader code; `tools\gcndis.py --census` reads it |
| `local\captures\ps4-compare` | dir | PERMANENT | | by hand (`frames.ps1` inside it) | frames pulled from the owner's PS4 videos at native size, and the script that pulls them |
| `local\captures\compute-check` | dir | SCRATCH | item | the port (`compute_check`) | details of compute programs that differ from the interpreter |
| `local\captures\gcn` | dir | SCRATCH | item | the port (`shader_dump`) | GCN code of translated programs |
| `local\captures\spirv` | dir | SCRATCH | item | the port (`shader_dump`) | translated SPIR-V, for `spirv-val` |
| `local\captures\spirv-packs` | dir | SCRATCH | item | the port (`scan_dump_a/b`) | translations of pack programs, for `spirv-val` |
| `local\captures\textures` | dir | SCRATCH | item | the port (`gpu_dump_textures`) | texture dumps |
| `local\captures\refused` | dir | SCRATCH | item | the port (`shader_dump`) | code of refused programs |
| `local\captures\button-icons` | dir | SCRATCH | item | the port (`button_icons_find`) | pictures of the glyph atlas |
| `local\captures\brightness` | dir | SCRATCH | item | test runs (26/11) | brightness pictures |
| `local\captures\burst-*` | dir | SCRATCH | item | test runs (16/11, `gpu_save_burst`) | bursts of frames |
| `local\captures\walk*` | dir | SCRATCH | item | test runs (15/11) | pictures of walks |
| `local\captures\dlss-*` | dir | SCRATCH | item | test runs (26/11) | DLSS light and sharpness pictures |
| `local\captures\early-on` | dir | SCRATCH | item | a test run (15/11) | pictures |
| `local\captures\far-blur` | dir | SCRATCH | item | test runs (27/11) | far blur pictures |
| `local\captures\show*` | dir | SCRATCH | item | the port (`gpu_show`) | a pass shown on screen |
| `local\captures\gpu-*` | file | SCRATCH | item | the port (`gpu_save`, `gpu_save_motion`) | saved pictures and raw pictures of a frame |
| `local\captures\proof-*` | file | SCRATCH | item | the port (`proof_at`, `proof_frames`) | a picture proof's frames; `tools\proof.ps1` moves them to `out\proof\<name>` when the run ends |
| `local\captures\tex-*` | file | SCRATCH | item | the port (`gpu_dump_texture`) | raw texture dumps |
| `local\captures\frame-*` | file | SCRATCH | item | the port (`gpu_trace`) | traces of a frame |
| `local\captures\cpu-samples.txt` | file | SCRATCH | item | the port (`cpu_samples`) | where the processor's time went |
| `local\captures\*.png` | file | SCRATCH | item | old test runs and picture tools | loose pictures |
| `local\cache\compute` | dir | MANAGED | | the port (kept compute programs, translations, pipeline records; `graphics\` only with `gpu_prepare_at_start=0` since 11/12/2026) | translations: `tools\cache-retire.ps1` (task 2) on this PC; in a player's copy the port deletes other translator versions' files itself (11/12/2026, `gpu_cache_retire`) |
| `local\cache\*` | dir | SCRATCH | item | the port (`gpu_cache_name=<name>`) | caches of cold test runs |
| `local\handoff\work` | dir | SCRATCH | each inside | the sessions, Codex | drafts, and the evidence that answers, maps, task sheets and skills cite: an item another file names stays (the rule above) |
| `local\handoff\answers` | dir | PERMANENT | | Codex | Codex's answers |
| `local\handoff\judge` | dir | PERMANENT | | the judge session | its brief and verdicts |
| `local\handoff\map` | dir | PERMANENT | | the sessions | the record of checked answers |
| `local\handoff\research` | dir | PERMANENT | | the research session | research reports |
| `local\handoff\tasks` | dir | PERMANENT | | the sessions | Codex's task sheets |
| `local\handoff\*` | file | PERMANENT | | the sessions | plans in use (`light-trails-plan-0912.md`...), queues, the Codex runner's scripts |
| `local\user` | dir | OWNER | | the port, the launcher | the owner's saves, settings, controls, the player's pipeline list and driver cache |
| `local\save-backups` | dir | OWNER | | the launcher (15/11) | saves zipped before a play |
| `local\test-saves` | dir | PERMANENT | | by hand | fixed saves for tests |
| `local\analysis` | dir | PERMANENT | | `tools\selfdump.py`, by hand | the census of imports and analyses of the game's executable |
| `local\names` | dir | PERMANENT | | by hand | NID to name dictionary, for logs |
| `local\game-bin` | dir | PERMANENT | | by hand | `eboot.bin`, `libc.prx`, `libSceFios2.prx` of update 1.07 |
| `local\play` | dir | PERMANENT | | `launcher\publish.ps1` | the owner's play copy: the launcher and the port it starts |
| `local\pgo` | dir | PERMANENT | | `tools\pgo.ps1` | the profile `build.ps1` builds with |
| `local\progress` | dir | PERMANENT | | `tools\speed.ps1`, `tools\owner-page.ps1`, `tools\proof-keep.ps1` | `speed.csv` (every speed measurement, written by the tool), `painel.html` (the owner's page, made again by `build.ps1` and `speed.ps1`) and `proofs\<name>\` (approved picture proofs on his page, put there by `tools\proof-keep.ps1`) |
| `local\guard` | dir | PERMANENT | | `tools\guard.ps1` | results of the guard |
| `local\refs` | dir | PERMANENT | | by hand | feedback notes |
| `local\tools` | dir | PERMANENT | | by hand | scripts in use that are not versioned (`record-all.ps1` remakes the replay recordings, `speed-progress-xlsx.py` and `-check.py` made the owner's old speed spreadsheet, not kept since 10/12/2026: speed numbers are in `local\progress\speed.csv`) and tools of the legacy build (save capture, icon) |
| `local\dlss` | dir | PERMANENT | | by hand | NVIDIA's `nvngx_dlss.dll` (`dlss_dir`) |
| `local\button-icons` | dir | PERMANENT | | the icon tools | button icon studies |
| `local\legacy-tools` | dir | PERMANENT | | by hand | `bench.ps1`, `gputrace.ps1` of the legacy build |
| `local\docs-antigos` | dir | PERMANENT | | the sessions | old copies of documents |
| `local\m1-reports` | dir | PERMANENT | | the sessions | milestone 1 reports |
| `local\handoff` | dir | PERMANENT | | the sessions | plans, tasks, answers (its rows above) |
| `local\captures` | dir | PERMANENT | | many | pictures and dumps (its rows above) |
| `local\cache` | dir | MANAGED | | the port | caches (its rows above) |
| `local\quarantine` | dir | MANAGED | | `tools\cache-retire.ps1`, `tools\housekeeping.ps1` | what left, by batch, with `manifest.txt`; a batch is emptied only by `tools\housekeeping.ps1 -EmptyBatch <date>` on the owner's order, which keeps its manifest as `emptied-<date>.txt` |
| `local\user-test` | dir | TEST-HOME | | `tools\shots.ps1` and the other test scripts | the test runs' saves and settings |
| `local\user-acc` | dir | TEST-HOME | | the acceptance tests of 09/12 | the test runs' saves and settings |
| `local\logs\sessions` | dir | OWNER | | the launcher | the owner's play sessions (log, inputs, his "what I saw" notes); the launcher reads them (keeps 30, Create report) |
| `local\logs\play` | dir | MANAGED | | the launcher, the port | the log of the session being played; the launcher reads it into the session when the game closes |
| `local\logs` | dir | SCRATCH | each inside | the port, the tools | logs (an item that holds `moment-*` stays) |
| `local\gpu-audit-before` | dir | SCRATCH | each inside | an audit of 05/12 | pictures before a change |
| `local\gpu-audit-after` | dir | SCRATCH | each inside | an audit of 05/12 | pictures after a change |
| `local\housekeeping.json` | file | PERMANENT | | by hand | the places outside the project where `tools\housekeeping.ps1` looks for names of `local\handoff\work` items (`cite_places`: skills, memory, Desktop files); kept out of the versioned script |
| `local\*` | file | PERMANENT | | the sessions, the launcher | settings and notes (`ssn.cfg`, `launcher.json`, `backup.json`, release notes...) |
| `out\release` | dir | SCRATCH | each inside | `tools\package.ps1` | the release zips and `latest.json`; `tools\update-publish.ps1` reads them |
| `out` | dir | SCRATCH | each inside | the test scripts, the build checks | test output: logs, pictures, small test programs |
<!-- registry:end -->
