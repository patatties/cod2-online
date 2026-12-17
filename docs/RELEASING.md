# Releasing (for the release manager)

Only the release manager merges PRs and releases; other threads/agents open PRs only. Work handed over by the coordinator (who does QA) is pre-approved by Peter; anything else needs his approval.

Public repo: `github.com/patatties/cod2-online`. It holds only our own files. A release carries assets that the
launchers (private `CoD2Online.exe` and the public variant) fetch at every start (`launcher\update.h`, docs\LAUNCHER.md):

| Asset | Content |
|---|---|
| `manifest.json` | format, version, package name/size/SHA-256, file list (path, size, SHA-256) |
| `cod2online-mod-<version>.pkg` | our files only: `mss32.dll` (proxy), `patches\*.patch` (menu patches: `joinserver.menu.patch`, `options_look.menu.patch`, `ingame.menu.patch`, `options.menu.patch`; applied on the user's machine) |
| `CoD2Online-Prelauncher.exe` | the prelauncher (our own exe, `launcher\prelauncher`); `manifest.json` names it under `prelauncher` (file, version, size, SHA-256). Prelaunchers update themselves from it (docs\PRELAUNCHER.md). Must contain the Discord webhook: `secrets\discord_webhook.txt` present at build time (`build.bat` warns if not). |
| `CoD2Online-Launcher.exe` | the bare launcher stub (`build\launcher\launcher.exe`, no payload); `manifest.json` names it under `launcher`. Every `CoD2Online.exe` (launcher 0.2.2+) rebuilds itself around it when it is newer (docs\LAUNCHER.md "Launcher self-update"). A launcher change: bump `launcher\version.h`. |
| `twofly.json` | the TwoFly manifest (id, title, type, version, entry, update, save_dir, multiplayer). Kept in the repo root (`twofly.json`) and uploaded with every release, like `checksums.txt`. |

Never in a release: any Activision file, `steam_api.dll`, `mss32_orig.dll`, the private `CoD2Online.exe` (+ `CoD2Online.bin*`, game inside).
Never an iwd or a (stock or edited) menu: those are Activision-derived; the launcher builds `zz_cod2online.iwd` itself.
The launcher accepts only `mss32.dll` and `patches\<name>.patch` from a manifest, whatever it says.

## Procedure
1. Bump `VERSION` (e.g. `0.2.0`); it must be greater than the last release. Commit it.
2. `build.bat` (builds `build\mss32.dll` with that version, stages `build\mod`).
3. `tools\release\make-modpkg.bat` -> `build\release\cod2online-mod-0.2.0.pkg` + `manifest.json` + `CoD2Online-Prelauncher.exe` + `CoD2Online-Launcher.exe`.
   It refuses to run if `mss32.dll` does not contain the VERSION string (stale build) or if a file is missing.
4. Test offline first: `powershell -ExecutionPolicy Bypass -File tests\run_background_test.ps1 -Mode update` and `-Mode prelauncher`.
   A new prelauncher version: bump `launcher\prelauncher\version.h` (the manifest takes the version from the exe).
5. Tag and release (the tag must equal the manifest version, `v` + VERSION; /releases/latest ignores drafts and pre-releases):
   ```
   git tag v0.2.0
   git push origin main v0.2.0
   gh release create v0.2.0 build\release\cod2online-mod-0.2.0.pkg build\release\manifest.json build\release\CoD2Online-Prelauncher.exe build\release\CoD2Online-Launcher.exe twofly.json --repo patatties/cod2-online --title "CoD2 Online 0.2.0" --notes-file build\release\notes-0.2.0.md
   ```
6. Do NOT put anything on `W:\` or in OneDrive after a release (Peter, 2026-12-11): no new private exe, no copies. Existing private exes
   (launcher 0.2.2+) update themselves (mod, prelauncher, launcher) from the release above. Only a game-payload change needs a new
   private exe (`tools\pack\make-full.bat` -> exe + `CoD2Online.bin*`); report that instead of building or copying it unasked.
   Format change (VFS repack, launcher 0.3.0): old exes rebuild their old-format payload around the new stub and do not match it,
   so an exe older than the VFS repack must be replaced once by hand (the new build is exe + `.bin` parts).

Before pushing run the audit: `git log --all --stat` and `git ls-files` show no `*.iwd`, `*.menu`, `*.exe`, `*.dll`, `steam_api.dll`, no Activision files
(`git rev-list --all --objects | findstr /i "\.menu \.iwd"` must print nothing).

## Release notes
TwoFly shows the GitHub release notes as plain text under "What's new" (Peter, 2026-12-13; gamesdev-tracker issue 18). So:
- English only.
- Start with what changed for the player: `New:`, `Changed:` or `Fixed:`, one short line per change. No heading or intro above it.
- Component versions, build details, hashes and install steps go below that under `Details`, or in the README.
- It must read well as plain text: no images, tables or bold, and no links needed to understand it.
- Describe only what the commits since the last published release show (a tag without a release does not count). Don't guess.
- Save the notes as UTF-8 without BOM and pass them with `--notes-file`.

```
- New: enter your CD key on the PLAY tab.
- Fixed: a clear message when a server refuses your valid CD key.

Details
- Prelauncher 0.3.1, launcher 0.2.2.
```

To correct notes later, use only `gh release edit vX.Y.Z --notes-file <file>`; leave tag, assets and latest/pre-release state alone.

## Behaviour and rollback
- A launcher uses a release only if its version is newer than the mod it already has; the check happens on every start (3 s timeouts, offline = skip).
- Installed versions live in `%LOCALAPPDATA%\CoD2-Online\mod\<version>\`; the newest two valid ones are kept. A damaged one is skipped
  automatically (falls back to the previous one, then to the payload's own mod).
- Rolling back a bad release: publish a NEW higher version containing the old files (launchers never downgrade); to get a single machine
  back, delete its `mod\<version>` folder and start with `--no-update`.
- Trust: integrity comes from the HTTPS release feed + SHA-256 in the manifest. There is no code signing yet; whoever controls the repo
  controls the DLL users run. Protect the repo accordingly (2FA, no untrusted collaborators).
