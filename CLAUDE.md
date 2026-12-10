# CoD2 Online

Mod voor Call of Duty 2 (1.3) die het spel betrouwbaar laat draaien op Windows 11, alles in één .exe verpakt,
met Steam-lobby's (Spacewar, AppID 480) en een serverbrowser zodat vrienden makkelijk bij elkaar kunnen joinen.

## Programmeerregels van Peter

Deze regels gelden voor iedereen die in deze repo werkt (mensen, Claude, agents):

- De coordinator ontwikkelt niets zelf en zoekt zelf niets uit, behalve heel korte snelle dingen. Al het grotere werk gaat naar sub-agents/threads. De coordinator blijft beschikbaar voor communicatie terwijl de agents werken.
- Gebruik modellen die passen bij de taak, binnen de usage limits. Is een taak te pittig, geef hem aan een sub-agent met een sterker model.
- Mod builds tonen ergens klein in het main menu het versienummer van de mod (voor troubleshooting en testen).
- Mods en exe's die in publieke repo's worden bijgehouden moeten bij het starten auto-updaten.
- Games die naar 1 .exe worden gerepackt zijn stateless: game-instellingen en stateful informatie worden opgeslagen in de gebruikersprofielmap Documenten\My Games\.
- Games worden gemoderniseerd met courante LAN- en Steam-communicatie. De interface past bij hoe het spel altijd was, maar maakt online spelen via Steam makkelijk. Voor games die niet (of lastig) op Steam te krijgen zijn of niet Steam-native zijn: gebruik Spacewar (AppID 480). Voeg een lobby-browser toe zodat mensen makkelijk lopende games vinden.
- Testruns die de gebruiker NIET betrekken draaien zelfstandig in de achtergrond: zonder geluid en zonder muis/toetsenbord te grabben, zodat de gebruiker ongestoord op de ontwikkelserver kan doorwerken.
- Releases worden aangemaakt via een losse release-agent.
- Deze regels horen ook in CLAUDE.md / AGENTS.md van elke repo in dit project; een thread die in een repo werkt voegt ze toe als ze ontbreken.

## Projectbesluiten (Peter, 2026-12-10)

- Basis = de volledige Steam-installatie van CoD2 1.3 (AppID 2630): `C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 2`.
  `W:\Call of Duty 2` is een onvolledige oude kopie; die gebruiken we alleen voor profielen/saves. Beide mappen nooit wijzigen.
- Geen third-party mods meegeleverd. Geen anti-cheat (PunkBuster valt weg).
- Spelbestanden (iwd's, exe's, dll's van Activision) komen NOOIT in git of in een publieke release.
  De publieke repo + auto-update bevatten alleen de mod/patch-DLL en launcher; de complete 1-exe build is privé
  (voor vrienden die CoD2 zelf bezitten). `.gitignore` bewaakt dit.
- Mod-state (config, saves, Steam-instellingen) in `%USERPROFILE%\Documents\My Games\CoD2-Online\`.

## Build

- Toolchain: MSVC 2022 BuildTools, x86 (het spel is 32-bit). `vcvars32.bat` staat in
  `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\`.
- Uitvoer in `build\` (genegeerd door git). Bouwen: `build.bat` -> `build\mss32.dll` (versie uit `VERSION`).
- Architectuur, hookpunten en exe-adressen: `docs/ARCHITECTURE.md`; fixes: `docs/FIXES.md`.

## Testen

- Automatische tests draaien het spel windowed, zonder geluid, zonder muis/toetsenbord-grab en bij voorkeur
  verborgen/offscreen, of als dedicated server. Nooit fullscreen spelen tijdens achtergrondtests.
- `tests\run_background_test.ps1`: self-test (zonder Steam) + client/dedicated op een onzichtbare desktop.
  De Steam-exe heeft Steam DRM: client/dedicated tests draaien alleen als de Steam-client al draait.
