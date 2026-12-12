# Download packages and releases

How the port reaches a player who is not the developer. Written on 05/12/2026.

## The two packages

`.\tools\package.ps1 -Version <x.y.z>` makes, from the tested build in `build\RelWithDebInfo`:

| File (in `out\release`) | Edition | What differs |
|---|---|---|
| `SecondSon-<version>-win64.zip` | `release` | Only plays: no F8 marks, no recorded inputs, no question after playing, no report button. |
| `SecondSon-<version>-win64-testers.zip` | `testers` | What a report needs: F8 marks (`--moment_report=1`, about 110 MB a mark), the input tape (`--input_record`), the "what did you see" box, and **Create report**. Not the replay recording of a mark (`--moment_replay=0` since 10/12/2026: 1.7 to 2.5 GB a mark, never part of a report); only the developer's own copy, inside the project, makes it. |

The programs in the two are the same. `edition.txt` beside the launcher tells them apart (`AppPaths.Edition`; no such file, as in the developer's `local\play`, means testers).

A package holds: `SecondSon.exe` (the launcher, with .NET inside it: nothing to install), `ssn.exe`, the optional bridges (`ssn_dlss.dll`, `ssn_fsr.dll`, `ssn_dlssg.dll`), AMD's signed FSR runtime (three DLLs of FSR SDK 2.4.0, about 70 MB, under AMD's own licence: binary form only, with the notice in `licenses\AMD-FSR-SDK-license.md`), Streamline (MIT), Microsoft's C++ runtime DLLs (app-local), `assets\`, `licenses\`, `README.txt` and `LEIAME.txt` (`docs\package\`), `edition.txt`, `version.txt`. Nothing of the game.

## It runs from any folder

A copy inside the project finds the project folder by going up to `AGENTS.md` and `src\`. A package has no project above it, so:

- `ssn.exe` (`FindRoot` in `src\core\config.cpp`) takes its own folder as the root;
- the launcher (`AppPaths.Packaged`) takes its own folder as the root and expects `ssn.exe` beside it;
- both keep everything they write in `local\` there (`local\user` saves, `local\logs`, `local\cache`, `local\launcher.json`, `local\reports`).

The player may keep the saves elsewhere (first-start step 2 or Settings > Game and saves): `LauncherSettings.SavesFolder`, handed to the port as `--user_dir`. Saves already in the old folder are left there, never moved or deleted.

## NVIDIA's files: not in the packages, fetched by the launcher

The owner, 05/12/2026: "essas dependecias da amd e nvidia e qualquer outro programa de terceiros que a gente usou precisa ser baixado separadamente". The licences were read that day:

| Files | Licence | In the packages? |
|---|---|---|
| AMD FSR SDK 2.4.0 (`amd_fidelityfx_*_vk.dll`) | AMD's: binary redistribution with the notice | Yes, with `licenses\AMD-FSR-SDK-license.md` |
| Streamline (`sl.*.dll`) | MIT | Yes, with its notice |
| Microsoft C++ runtime (`msvcp140*.dll`, `vcruntime140*.dll`) | Visual Studio's redistributable files, app-local | Yes |
| .NET (inside `SecondSon.exe`) | MIT | Yes |
| **NVIDIA `nvngx_dlss.dll`, `nvngx_dlssg.dll`** | NVIDIA RTX SDKs licence: forbids use that would put the SDK under an open-source licence (4e) and asks for NVIDIA's marks on splash and credits screens, with NVIDIA's approval (supplement 7.1) | **No** |
| **NVIDIA `NvLowLatencyVk.dll`** (Reflex) | NVIDIA's SDK licence | **No** |

The launcher fetches the last three on the player's click (`Core\NvidiaFiles.cs`): the offer shows on an NVIDIA card when they are missing, in the first-start step 4 and in Settings > Screen and picture, with a button to NVIDIA's licence. They come from NVIDIA's own GitHub, at the versions the port was built with (`NVIDIA/DLSS` tag v310.9.16 `lib/Windows_x86_64/rel/`, `NVIDIA-RTX/Streamline` tag v2.14.16 `external/reflex-sdk-vk/lib/`, the last through GitHub's large-file address), and each is kept only if its SHA-256 is the known one. Without them the port runs with FSR.

`tools\package.ps1 -Nvidia` still adds them, for a private share only. The releases v0.1.0 to v0.3.0 carried them and were deleted from GitHub on 05/12/2026 at the owner's word, with their tags (they pointed at 2445e2f, 634078a, eded7de); the version numbers start again at 0.1.0 without NVIDIA's files.

Checked on 05/12/2026: a testers' zip in an empty folder (built as 0.4.0, the same programs published as 0.1.0), first-start step 4 shows the offer, **Download from NVIDIA** fetched the three files (hashes as above), and a play with DLSS Balanced started DLSS ("DLSS is ready on the port's device"), exit code 0. Not checked: DLSS Frame Generation with the fetched files (it needs the window to have the focus), a PC without an NVIDIA card (the offer must not show).

## A tester's report

**Create report** (Settings > Sessions and reports; `Core\Reports.cs`) packs the last kept session into `local\reports\SecondSon-report-<date_time>.zip`: the port's log, the F8 marks (pictures, the two seconds before, the save, the inputs, the sound), the input tape, `what-i-saw.txt`, and `report.txt` (the port's version line, the edition, Windows, processor threads, memory). About 21 MB with one mark. The tester sends that one file; the developer unpacks it next to the owner's sessions and reads it the same way.

### Send report (05/12/2026)

A testers' package made on a machine that has a receiver set up carries `report-service.txt` (the receiver's address, nothing else) and its launcher shows **Send report** beside Create report: it makes the same zip and uploads it. The release package never has the file.

- **The receiver** is `tools\report-service\worker.js`: a Cloudflare Worker with one Workers KV namespace (bound as `REPORTS`), on the free plan with no payment method, so it cannot cost money: at a free limit it refuses, and the launcher keeps the zip and says where it is. Anyone can send (no key in the package); only the holder of the Worker's secret `ADMIN_KEY` can list, read or delete. Limits: parts of at most 21 MiB (the launcher cuts at 20), 8 parts a report, 10 reports a sender a day (the sender is a hash of the address; the address is not kept), 800 MB waiting in all, everything gone by itself after 30 days.
- **This machine's side**: `local\report-service.json` holds `{"url", "admin_key"}` (never printed, never in the repository). `tools\reports.ps1` fetches what waits into `local\reports-in\`, unpacks each into `local\logs\friends\<received>_<id>\` (the same files as one of the owner's sessions) and deletes it at the receiver; `-List` only looks, `-Keep` leaves them there. A report is someone else's file: it is unpacked as data, nothing in it is run.
- **Setting a receiver up** (the owner did it once, 05/12/2026): a Cloudflare account; Storage and databases > Workers KV > a namespace; Compute > Workers and Pages > a Worker with the code of `worker.js`; in its Settings a KV binding named `REPORTS` and a secret named `ADMIN_KEY` with the key of `local\report-service.json`.
- KV lists lag behind writes by up to half a minute: a report just sent shows in `-List` a little later, and the Worker checks a report's parts by their own keys, not by a list (the first launcher test got "parts do not add up" for that reason; the launcher also asks "done" again for up to a minute).

Checked on 05/12/2026: a 21 MiB two-part file sent with curl, listed, fetched identical, deleted; the refusals (no header 400, 22 MiB part 413, wrong size 400, no key 403); then from a testers' zip in an empty folder: a play with one mark, **Send report**, `tools\reports.ps1`: the zip on this machine is byte for byte the one the launcher made (20.4 MB, 19 files). Not checked: a report of more than one part's worth of marks from a real tester, the daily and room limits being reached.

## The check before a release

1. `.\build.ps1`, the usual tests of the change.
2. `.\tools\package.ps1 -Version <x.y.z>`.
3. Unpack the testers' zip into an empty folder outside the project and run `.\launcher\shot.ps1 -Exe "<folder>\Second Son\SecondSon.exe" -Packaged` (the first-start steps, pictured), then with a `local\launcher.json` there holding `"SetupDone": false`, a game folder and `"Display": 2`: `-Packaged -Finish -Play -Seconds 420`, and once more with `-Play -Seconds 110 -Report` and `"ExtraArguments": "--moment_at=75"` for a mark and a report.
4. The session's `session.txt` must say exit code 0 and 0 error lines, and the log must name the package's own `assets\` and `local\`.

Done on 05/12/2026 with version 0.1.0: the EU copy for 7 minutes (first start: prepared in 24 s) and the US copy with one mark and a report, both exit code 0, 0 error lines.

## Releasing without waiting for the owner (11/12/2026)

The owner, 11/12/2026 (`local\handoff\night-2026-12-11.md`, part 4): from now on the main session publishes a new version by itself, on GitHub and on the update list, **only when all of these pass**; if one fails, the version stays ready and unpublished, with the reason on the owner's page ("Open now"):

1. The guard: `tools\guard.ps1` ends in PASS.
2. A real copy of the previous version updates to the new one through the launcher and starts the game (`tools\report-service\update-launcher-test.ps1` against the list, then a play).
3. When the version deletes or moves files on the player's disk: a test on a real copy showing that only what should leave left, and that the game runs afterwards.
4. The judge's verdict OK on the whole version.

**Numbering `0.A.B` (the owner, 11/12/2026):**
1. A bug fix: B goes up by 1 (0.2.2 becomes 0.2.3).
2. Something new, a faster game included: A goes up by 1 and B goes back to 0 (0.2.x becomes 0.3.0).
3. A version with both follows rule 2.
4. Several fixes ready together go out in one version, and the number goes up once.
5. Check that the new number was never used (a tag, a release, a deleted release in this file's history: 0.3.0 was released and deleted on 05/12/2026, and a test package was built as 0.4.0 that day, so the next "something new" version is 0.5.0); if it was, take the next one.

## Version names (09/12/2026)

A version is `X.Y.Z`, or `X.Y.Z` and one letter (`0.1.0b`). `tools\package.ps1` and `launcher\publish.ps1` give .NET the numbers as the launcher's version and the whole name as its informational version (the corner of the window shows that); `version.txt`, the zips and the update list carry the whole name. The launcher's update check reads the numbers only and offers only a higher one: a version that differs from the installed one only in its letter is never offered.

**Numbering from 10/12/2026 (the owner):** (a) the version number only goes up; (b) the launcher compares only the three numbers, so a new letter alone never makes an update offer: a new version is a new number; (c) 0.1.0b was the last version with a letter. The fix of the disk wear was released again as **0.2.2** (above 0.2.0 and 0.2.1, so their launchers offer it; 0.1.0b's too). `node tools\report-service\update-test.mjs check <version>` checks the list every launcher gets off the air; `serve <port>` with `tools\report-service\update-launcher-test.ps1` updates a real old package through it.

On 09/12/2026, at the owner's word, the releases v0.1.0 to v0.2.1 and their tags were deleted from GitHub (their cache writing wore the disk: CHANGELOG 09/12) and the fixed build was released as **0.1.0b**, the only release. A launcher of 0.2.0 or 0.2.1 is not offered it (its number is lower): those copies are replaced by hand.

On 10/12/2026, again at his word ("apaga o 0.1.0b e coloca esse no lugar dele"), that release and its tag were deleted and the build of commit 392f279 (a testers' package no longer records 2 GB per F8) was released under the same name, 0.1.0b; the receiver's zips were written over. A copy of the first 0.1.0b is not offered the second (the same number). To replace a release under its own name: `gh release delete <tag> --cleanup-tag --yes`, `tools\package.ps1`, `gh release create <tag> ... --target <commit>`, `tools\update-publish.ps1`.

On 10/12/2026 (evening), at his order (`local\handoff\release-0.2.2.md`), the numbering went up again: the same fix plus that day's changes (commit aca32f2) was released as **0.2.2**, on GitHub (Latest) and on the update receiver; launchers of 0.2.0, 0.2.1 and 0.1.0b offer it by themselves. After the live check (a real 0.2.1 copy updated through the receiver) the release v0.1.0b and its tag were deleted: v0.2.2 is the only release. 0.1.1 and 0.1.2 have no update check: only a download by hand reaches them.

On 11/12/2026, under the owner's rule of that day ("Releasing without waiting for the owner"), the main session released **0.5.0** (commit e0dd6da) when the guard, a real 0.2.2 copy updating to it, the real-copy tests of the old-translations clean-up and the judge's OK were in; launchers of 0.2.0, 0.2.1, 0.1.0b and 0.2.2 offer it (checked against the live list: CHANGELOG 11/12). v0.2.2 stays on GitHub. The same day **0.5.1** (commit 251c926: a DLSS setting of 0.5.0 that cost 0.36 ms in the fire for nothing, off again) went out the same way, checked live from a real 0.5.0 copy. Then **0.5.2** (commit 7c6972c: the fire's ember streaks gone with DLSS and FSR, about 0.36 ms in the fire), checked live from a real 0.5.1 copy. Its notes in the update list (the launcher's offer window) still say the fire fix's cost is "with DLSS"; GitHub's say "with DLSS or FSR": the next `update-publish` carries the corrected words. On 12/12/2026 **0.5.3** (commit 04a4b46: far fewer copies of the neon shots' bursts on far scenery at Quality and Balanced, the fire's fix done by the ceiling) went out the same way, checked live from a real 0.5.2 copy.

## Updates (08/12/2026)

The launcher of a package offers a newer version by itself (`launcher\SecondSonLauncher\Core\Updates.cs`): Ignore, See what changed, Update. It reads an **update list** at the address in `update-service.txt` beside it:

```json
{ "version": "0.1.3", "date": "2026-12-08", "notes_en": "...", "notes_pt": "...",
  "release": { "url": "https://.../SecondSon-0.1.3-win64.zip", "sha256": "...", "size": 126407729 },
  "testers": { "url": "https://.../SecondSon-0.1.3-win64-testers.zip", "sha256": "...", "size": 126407912 } }
```

- `tools\package.ps1 -Version x.y.z -Notes <file>` writes it as `out\release\latest.json` (the notes file: English, a line `---`, Portuguese). With `local\update-service.json` (`{"list": "<https address of latest.json>", "downloads": "<https address the zips are under>"}`) the packages carry `update-service.txt` and the list has the real addresses; without it, no package looks for updates.
- To release (since 10/12/2026): `gh release create v<version>` with the two zips (GitHub, the repository is public), then `tools\update-publish.ps1 -Version x.y.z`: it points the list's zips at that release's assets (`https://github.com/<owner>/<repo>/releases/download/v<version>/<zip>`, same SHA-256 and size), downloads each from GitHub until it comes whole and matches, and only then puts the list on the receiver. `-WriteListOnly` writes the list for an off-the-air test (`node tools\report-service\update-test.mjs serve <port> --as-is` with `tools\report-service\update-launcher-test.ps1`); `-RemoveReceiverZips` removes the zips the receiver kept before. **Never delete or rename the GitHub release the live list points at:** a new version's list goes up first, and only then may an older release go (the judge, 10/12/2026).
- Update: the zip of the copy's edition goes to `local\updates`, is checked against its SHA-256 and unpacked; `local\updates\apply.ps1` copies it over the folder after the launcher closes and opens the new launcher (log `local\updates\apply.log`). `local\` is never touched. "Ignore" keeps `IgnoredUpdate` in `local\launcher.json`; a later version is offered again.
- Test without a server: `SECONDSON_UPDATE_URL=<local path of a list>` (the list's `url`s may be local paths too).
- Where they live: the list on the reports' receiver (`tools/report-service/worker.js`, `GET /update/list`; its address is only inside the packages); the zips on GitHub, as the release's assets. Until 10/12/2026 the zips were on the receiver too (`GET /update/file/<name>`, KV parts), but it cut most downloads short that day (CHANGELOG 10/12/2026); the Worker on the air was not changed, and its zips were removed.
