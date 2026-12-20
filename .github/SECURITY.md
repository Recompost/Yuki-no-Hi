# Security policy

Yuki no Hi is an unofficial, MIT-licensed fan project (see
[DISCLAIMER.md](/DISCLAIMER.md)). It is maintained by volunteers, so there
is no bounty and no guaranteed response time, but security reports are taken
seriously and answered first.

## Supported versions

| Version | Supported |
|---|---|
| Latest 1.x release | yes |
| Older 1.x releases | no: update to the latest 1.x first and check the issue is still there |
| 0.x betas and builds from source of an untagged commit | no |

Fixes are released as a new 1.x version. The release notes say when a release
fixes a security issue.

## Reporting a vulnerability

**Please do not report security issues in public issues, discussions or pull
requests.**

- **Preferred:** GitHub private vulnerability reporting on the project's
  repository: https://github.com/Recompost/Yuki-no-Hi/security/advisories/new
  ("Report a vulnerability" on the Security tab).
- **Otherwise** (if private reporting is unavailable): open a public issue
  that says only that you have a security report and asks for a private
  channel, without any details.

Please include:

- the Yuki no Hi version (Settings > Help, `report.txt` "Version", or the
  release zip's name) and how it was started (`YukiNoHi.exe`, a launcher,
  a build from source);
- what an attacker controls (a crafted save state, a crafted disc image, a
  file next to the game, the download path ...) and what they gain;
- the steps to reproduce, and a proof of concept if you have one.

Do not send game data, copyrighted disc images or save states made from
someone else's game. A crafted test file you made yourself is fine; send it
privately. You will get an acknowledgement, and the fix will be co-ordinated
with you before anything is published. Tell us if you want to be credited.

## What Yuki no Hi does (the attack surface)

- **The installer** (`YukiNoHi.exe`, `setup/yuki-no-hi-setup.exe`) reads
  the player's own disc images (`.gdi`, `.cue`/`.bin`, `.chd`), checks it
  against the hashes in `setup/expected.json`, translates the game's program
  to C with the bundled Python, and compiles it **locally** with a compiler
  (llvm-mingw) that it downloads **once** from the URL compiled into it; the
  zip is checked against a pinned SHA-256 before it is unpacked, and a zip
  that does not match is deleted and refused. It writes
  only into the release folder and its cache folder
  (`%LOCALAPPDATA%\Yuki no Hi`, or the launcher's data folder).
- **The game** (`game\YukiNoHi.exe`) reads the player's own disc image or the
  installed game data, its settings (`yukinohi.ini`), the virtual memory card
  and save states, all in its own folder. It loads the system's Vulkan loader
  and the Segoe UI font from Windows.
- **The updater** (in the game, `dc-runtime/runtime/src/updater.c`; installing:
  `YukiNoHi.exe --apply-update`). It connects only when the player presses
  **Check for updates** or has turned on the daily check (off by default). It
  sends a GET to `https://api.github.com/repos/<repo>/releases/latest` with
  the user agent `Yuki-no-Hi-updater/<version>` and no cookies, credentials
  or identifying data, and ignores drafts and pre-releases. A download fetches
  the release's `SHA256SUMS.txt` and zip over HTTPS (WinHTTP, TLS 1.2 or
  newer). Only `github.com` and GitHub's download hosts are followed, at most
  5 redirects, with size limits. The zip's SHA-256 must match
  `SHA256SUMS.txt`, and every entry name is checked (no `..`, no absolute or
  drive paths, no device names, everything under `Yuki no Hi/`) before
  anything is unpacked into `update\staging` beside the game. The new
  release's own setup then rebuilds the game; the old version is backed up
  and put back if any step fails. The game and the release contain no way to
  point the updater elsewhere: the local test origin (plain HTTP to
  `127.0.0.1` or `localhost`) exists only in the project's test programs,
  compiled with `STILLBLEED_UPDATER_TEST`.
- **No other network features.** Apart from the installer's one compiler
  download and the updater, nothing connects to the internet. The bug
  reporter only writes a folder and a zip locally; "Open a bug report on
  GitHub" opens a prefilled page in the player's browser, and the player
  decides what to send.

## In scope

- Memory-safety or logic bugs that let a **crafted file** run code or write
  outside the game's folder: save states (`.ilbstate`), the virtual memory
  card (`saves\vmu_*.bin`), `yukinohi.ini`, the input scripts, disc images and
  the installed game data (`d2-disc1.sbd` to `d2-disc4.sbd`), `setup/expected.json`.
- The installer's download and unpacking: a way to make it accept a toolchain
  other than the pinned one, to write outside its folders (path traversal in
  the zip), or to run something it did not build.
- The updater: a way to make it install anything other than what the
  release's `SHA256SUMS.txt` vouches for, to contact a host other than
  GitHub's, to write
  outside `update\` while downloading or unpacking (path traversal, links),
  to send identifying data, to connect when the player has not asked, or to
  leave the install broken (neither the old version nor the new) after a
  failed update.
- The translator or compiler being steered by a crafted disc image into
  generating or running code other than the game's.
- Privacy leaks: a bug report, `setup.log` or other output that keeps the
  Windows user name, profile path or other personal data the redaction is
  meant to remove.
- Anything in the release zip that is not what the repository builds
  (compare with `SHA256SUMS.txt` and the reproducible-build hashes in the
  README).

## Out of scope

- The game itself doing what the Dreamcast would do. Save states are
  snapshots of the whole emulated machine: a state can put the game into any
  situation the console itself could be in, which is why the README says to
  load only states you trust. That is not a vulnerability unless it escapes
  the emulated machine.
- Antivirus or SmartScreen warnings about the unsigned programs or the local
  compiler (please still tell us in a normal bug report, so a false positive
  can be submitted to the vendor).
- An attacker who can already write to the game's folder or replace its
  programs, or who runs code on the player's computer.
- Copies of Yuki no Hi downloaded from anywhere but the official release page
  or a launcher that links to it.
- Bugs in third-party software we do not ship or that is not ours to fix
  (GPU drivers, the Vulkan loader, Windows, launchers): report those upstream.
  Issues in the components listed in
  [THIRD_PARTY_NOTICES.md](/THIRD_PARTY_NOTICES.md) as shipped are in scope
  as far as Yuki no Hi's use of them goes; we will forward them upstream.
- Cheats and assists: they change the game on purpose.
