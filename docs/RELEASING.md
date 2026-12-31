# Releasing (for the release manager)

Only the release manager merges PRs and releases; other threads/agents open PRs only. Work handed over by the coordinator (who does QA) is pre-approved by Peter; anything else needs his approval.

Public repo: `github.com/patatties/cod2-online`. It holds only our own files. A release carries assets that the
launchers (private `CoD2Online.exe` and the public variant) fetch at every start (`launcher\update.h`, docs\LAUNCHER.md):

| Asset | Content |
|---|---|
| `manifest.json` | format, version, package name/size/SHA-256, file list (path, size, SHA-256) |
| `cod2online-mod-<version>.pkg` | our files only: `mss32.dll` (proxy), `patches\*.patch` (menu patches: `joinserver.menu.patch`, `options_look.menu.patch`, `ingame.menu.patch`, `options.menu.patch`; applied on the user's machine) |
| `CoD2Online-Prelauncher.exe` | the prelauncher (our own exe, `launcher\prelauncher`); `manifest.json` names it under `prelauncher` (file, version, size, SHA-256). Prelaunchers update themselves from it (docs\PRELAUNCHER.md). Must contain the Discord webhook: `secrets\discord_webhook.txt` present at build time (`build.bat` warns if not). |
| `CoD2Online-Launcher.exe` | the bare launcher stub (`build\launcher\launcher.exe`, no payload); `manifest.json` names it under `launcher`. Every `CoD2Online.exe` (launcher 0.2.2+) replaces itself with it when it is newer (docs\LAUNCHER.md "Launcher self-update"). A launcher change: bump `launcher\version.h`. |
| `twofly.json` | the TwoFly manifest (id, title, type, version, entry, update, save_dir, multiplayer). Kept in the repo root (`twofly.json`) and uploaded with every release, like `checksums.txt`. |
| `twofly-mac.json` | the manifest of the Mac app `Call of Duty 2.app` (a copy of `mac\app\twofly.json`, see "Mac app" below); the app and TwoFly for Mac read it. Uploaded with every release. |
| `cod2-mac-launcher.sh` | the Mac app's launcher (`mac\app\launcher.sh`); installed apps take a newer one from here (see "Mac app"). Uploaded with every release. |
| `CoD2Online-mac-app.zip` | `Call of Duty 2.app` without the game's icon (`mac\app\build.py`): our own files only. Uploaded with every release. |
| `checksums.txt` | `<sha256> *<asset>` (lowercase hex), one line per other asset. The Mac app and TwoFly for Mac use `twofly-mac.json` and `cod2-mac-launcher.sh` only when they are listed here with their SHA-256. |

Never in a release: any Activision file, `steam_api.dll`, `mss32_orig.dll`, the private `CoD2Online.exe` (+ `CoD2Online.bin*`, game inside),
an app icon made from the game's exe (`AppIcon.icns`).
Never an iwd or a (stock or edited) menu: those are Activision-derived; the launcher builds `zz_cod2online.iwd` itself.
The launcher accepts only `mss32.dll` and `patches\<name>.patch` from a manifest, whatever it says.

## Procedure
1. Bump `VERSION` (e.g. `0.2.0`); it must be greater than the last release. Commit it.
2. `build.bat` (builds `build\mss32.dll` with that version, stages `build\mod`).
3. `tools\release\make-modpkg.bat` -> `build\release\cod2online-mod-0.2.0.pkg` + `manifest.json` + `CoD2Online-Prelauncher.exe` + `CoD2Online-Launcher.exe`.
   It refuses to run if `mss32.dll` does not contain the VERSION string (stale build) or if a file is missing.
   It signs `mss32.dll`, the prelauncher and the launcher first, before anything is packed or hashed, and stops without a `Valid` signature.
   Never change these files afterwards, and run it before `tools\pack\make-full.bat`.
4. Test offline first: `powershell -ExecutionPolicy Bypass -File tests\run_background_test.ps1 -Mode update` and `-Mode prelauncher`.
   A new prelauncher version: bump `launcher\prelauncher\version.h` (the manifest takes the version from the exe).
   The Mac app: `powershell -ExecutionPolicy Bypass -File tests\macpkg_test.ps1` (with `-Download` when its runtime pin changed).
5. Tag and release (the tag must equal the manifest version, `v` + VERSION; /releases/latest ignores drafts and pre-releases):
   ```
   git tag v0.2.0
   git push origin main v0.2.0
   python mac\app\build.py --out build\release\mac
   copy build\release\mac\twofly-mac.json build\release\
   copy build\release\mac\cod2-mac-launcher.sh build\release\
   copy build\release\mac\CoD2Online-mac-app.zip build\release\
   copy twofly.json build\release\twofly.json
   powershell -Command "Get-ChildItem build\release\cod2online-mod-0.2.0.pkg,build\release\manifest.json,build\release\CoD2Online-Prelauncher.exe,build\release\CoD2Online-Launcher.exe,build\release\twofly.json,build\release\twofly-mac.json,build\release\cod2-mac-launcher.sh,build\release\CoD2Online-mac-app.zip | ForEach-Object { (Get-FileHash -Algorithm SHA256 $_.FullName).Hash.ToLower() + ' *' + $_.Name } | Set-Content -Encoding ascii build\release\checksums.txt"
   gh release create v0.2.0 build\release\cod2online-mod-0.2.0.pkg build\release\manifest.json build\release\CoD2Online-Prelauncher.exe build\release\CoD2Online-Launcher.exe build\release\twofly.json build\release\twofly-mac.json build\release\cod2-mac-launcher.sh build\release\CoD2Online-mac-app.zip build\release\checksums.txt --repo patatties/cod2-online --title "CoD2 Online 0.2.0" --notes-file build\release\notes-0.2.0.md
   ```
   Then put the same release on the signed update list, always after GitHub and never before it:
   `python C:\DEV\GamesDev\_tools\r2\updates.py publish cod2-online` (it downloads the release from GitHub, checks it and reads it back).
6. Do NOT put anything on `W:\` or in OneDrive after a release (Peter, 2026-12-11): no new private exe, no copies. Existing private exes
   (launcher 0.2.2+) update themselves (mod, prelauncher, launcher) from the release above. Only a game-payload change needs a new
   private exe (`tools\pack\make-full.bat` -> exe + `CoD2Online.dat` + `CoD2Online.bin*`); report that instead of building or copying it unasked.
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

## Mac app (Call of Duty 2.app)
`mac\app\` is the source of `Call of Duty 2.app`: CoD2 Online on a Mac with Apple silicon (macOS 27+), natively on the Mach9
runtime (arm64 Wine + FEX + mtld3d, no Rosetta). It lives in `OneDrive\games\GamesMac\` next to `OneDrive\games\Games\` and
holds no game files: a double-click starts `../Games/CoD2 Online/CoD2Online.exe` (the Windows repack) as on Windows. The bundle:
- `Contents/MacOS/Call of Duty 2` = `launcher.sh` (bash 3.2: no heredoc and no apostrophe inside `$( )`/`${ }`; the test checks it);
- `Contents/Info.plist` from `Info.plist.in` (version = the manifest's `version`, `nl.patatties.cod2online`, macOS 27.0, arm64);
- `Contents/Resources/twofly.json` = `mac\app\twofly.json`: the Mach9 pin (name, tag, URL, SHA-256, size, minimum macOS, arch, wine
  path), `exe` relative to the app (`../../Games/CoD2 Online/CoD2Online.exe`), `env` (`TWOFLY_MAC=1`, `MTLD3D_CONFIG`), `settings`
  (dvars for `TWOFLY_COD2_SETTINGS`, only what `launcher\twoflysettings.h` AllowedName takes) and `update`;
- `Contents/Resources/AppIcon.icns`, made by `build.py --game-exe` from the game's own icon. Activision artwork: never in git, never
  in a public release; only in the copy in OneDrive (which holds the game anyway).

The app downloads the runtime once into `~/Library/Application Support/TwoFly/runtimes/mach9-<tag>` (size and SHA-256 checked) and
uses `prefix-mach9` there, the same files TwoFly for Mac uses. When that prefix has no CD key, it copies the one of TwoFly's own
prefix in (never logged). TwoFly for Mac reads the same manifest inside the app for its CoD2 card.

Updates, without touching OneDrive: at every start the app fetches `twofly-mac.json`, `cod2-mac-launcher.sh` and `checksums.txt`
from /releases/latest. When the manifest's `version` is higher than its own and both files match `checksums.txt` (and the launcher
passes `bash -n`), they are kept in `~/Library/Application Support/TwoFly/gamesmac-cache/` and used from the next start. So a change
of the Mach9 tag, the mtld3d options or the launcher: edit `mac\app\`, raise the manifest's `version` (semver, separate from
`VERSION`), run `tests\macpkg_test.ps1` (`-Download` for a new runtime pin) and release as usual.

Only a change of the bundle itself (Info.plist, icon, the update code of the launcher) needs a new copy in OneDrive, and only when the
coordinator asks: build it with the icon (`python mac\app\build.py --out build\mac-app --game-exe <CoD2MP_s.exe from the private game
sources>`) and place it FROM THE MAC (`ditto -x -k CoD2Online-mac-app.zip ~/Library/CloudStorage/OneDrive-*/games/GamesMac/`, through
the Mac access protocol). An app written from Windows reaches a Mac as cloud placeholders that LaunchServices refuses to open
("incorrect executable format") until they are downloaded, and OneDrive drops symlinks; an app written on the Mac keeps its modes and
runs. Nothing else goes into `OneDrive\games`: no runtime, no Mach9, no dev files. This is the one exception to step 6.

## Behaviour and rollback
- A launcher uses a release only if its version is newer than the mod it already has; the check happens on every start (3 s timeouts, offline = skip).
- Installed versions live in `%LOCALAPPDATA%\CoD2-Online\mod\<version>\`; the newest two valid ones are kept. A damaged one is skipped
  automatically (falls back to the previous one, then to the payload's own mod).
- Rolling back a bad release: publish a NEW higher version containing the old files (launchers never downgrade); to get a single machine
  back, delete its `mod\<version>` folder and start with `--no-update`.
- Trust: integrity comes from the HTTPS release feed + SHA-256 in the manifest. Our programs are code signed (0.2.36+), but the launcher does not check that: whoever controls the repo
  controls the DLL users run. Protect the repo accordingly (2FA, no untrusted collaborators).
