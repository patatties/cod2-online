CoD2 Online on a Mac with Apple Silicon

This folder lets TwoFly for Mac run CoD2 Online natively on Apple Silicon (macOS 27 or newer),
on the Mach9 runtime instead of through Rosetta. It holds no game files: the game is the one in
Games/CoD2 Online next to this folder.

- In TwoFly on the Mac, press PLAY on the Call of Duty 2 Online card as usual.
- The first PLAY downloads the runtime once (about 115 MB).
- The first time, macOS asks whether "wine" may access files managed by OneDrive: choose Allow
  (Wine reads the game from the shared folder). If you chose Don't Allow: System Settings >
  Privacy & Security > Files & Folders > wine, then press PLAY again.
- Settings, saves and your CD key are the same as before (My Games/CoD2-Online).
- Same game, protocol and ports as on Windows, so LAN games with Windows players stay the same.
- On an Intel Mac or an older macOS, TwoFly keeps starting the game the usual way.

Mach9: https://github.com/athei/mach9 (Zlib licence; Wine is LGPL). The licences come with
the downloaded runtime, in its share/licenses folder.
