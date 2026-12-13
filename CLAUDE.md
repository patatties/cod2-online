# CoD2 Online

Mod voor Call of Duty 2 (1.3) die het spel betrouwbaar laat draaien op Windows 11, alles in één .exe verpakt,
met Steam-lobby's (Spacewar, AppID 480) en een serverbrowser zodat vrienden makkelijk bij elkaar kunnen joinen.

## Werkplek en basisregels (Peter, 2026-12-13)

- **De basisregels staan in `W:\GamesDev\AGENTS.md`** (werkplek, TwoFly-integratie, modernisering, updates, repack, testen, releases). Lees die eerst; die gaan vóór de regels hieronder als ze botsen.
- Vaste naam van deze game: `call-of-duty-2` (register: `W:\GamesDev\GAMES.md`). Werk alleen in `W:\GamesDev\call-of-duty-2\`:
  - `mod\` = deze repo (`patatties/cod2-online`; mod-code en launcher/repack-code zitten voorlopig samen in deze ene repo);
  - `repack\` = (nog) leeg;
  - `work\` = werkbestanden, analyse, extra git-worktrees (bv. `work\release\` voor release-builds). Buiten git.
- Vanilla: `W:\vanilla\call-of-duty-2\` (alleen lezen). Zolang die er niet is, vallen de scripts terug op `W:\Call of Duty 2\` (alleen voor de retail-exe).
- Eindproduct (privé full exe): `OneDrive\Games\Games\CoD2Online.exe`.
- Tracker-labels: `game:call-of-duty-2` (en het oude `cod2`); `for:twofly` / `from:twofly` voor TwoFly.
- Oude mappen (`W:\CoD2-Online*`, losse exe's in `W:\`) zijn op 2026-12-13 verhuisd; resten staan in `W:\GamesDev\_oud\call-of-duty-2\`.

## Programmeerregels van Peter

Deze regels gelden voor iedereen die in deze repo werkt (mensen, Claude, agents):

- De coordinator ontwikkelt niets zelf en zoekt zelf niets uit, behalve heel korte snelle dingen. Al het grotere werk gaat naar sub-agents/threads. De coordinator blijft beschikbaar voor communicatie terwijl de agents werken.
- Gebruik modellen die passen bij de taak, binnen de usage limits. Is een taak te pittig, geef hem aan een sub-agent met een sterker model.
- Mod builds tonen ergens klein in het main menu het versienummer van de mod (voor troubleshooting en testen).
- Mods en exe's die in publieke repo's worden bijgehouden moeten bij het starten auto-updaten.
- Games die naar 1 .exe worden gerepackt zijn stateless: game-instellingen en stateful informatie worden opgeslagen in de gebruikersprofielmap Documenten\My Games\.
- Games worden gemoderniseerd met courante LAN- en Steam-communicatie. De interface past bij hoe het spel altijd was, maar maakt online spelen via Steam makkelijk. Voor games die niet (of lastig) op Steam te krijgen zijn of niet Steam-native zijn: gebruik Spacewar (AppID 480). Voeg een lobby-browser toe zodat mensen makkelijk lopende games vinden.
- Testruns die de gebruiker NIET betrekken draaien zelfstandig in de achtergrond: zonder geluid en zonder muis/toetsenbord te grabben, zodat de gebruiker ongestoord op de ontwikkelserver kan doorwerken.
- Releases worden uitsluitend uitgevoerd door één dedicated release manager-thread ("Releases beheren als release manager"). Andere threads/agents maken alleen PR's en mergen of releasen niet zelf.
- Deze regels horen ook in CLAUDE.md / AGENTS.md van elke repo in dit project; een thread die in een repo werkt voegt ze toe als ze ontbreken.

## Projectbesluiten (Peter, 2026-12-10)

- Basis = de volledige Steam-installatie van CoD2 1.3 (AppID 2630): `C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 2`.
  `W:\Call of Duty 2` is een onvolledige oude kopie (wordt vervangen door `W:\vanilla\call-of-duty-2`); die gebruiken we alleen voor profielen/saves en als bron van de officiële retail-1.3-`CoD2MP_s.exe` (LAN-modus). Beide mappen nooit wijzigen.
- **Steam alleen voor Steam-bezitters (Peter, 2026-12-10).** Wie CoD2 niet op Steam heeft, doet niet mee via Steam; het spel blijft werken in LAN/IP-modus voor wie een eigen retail-CD-key heeft. Nooit kopieerbeveiliging omzeilen (geen DRM-bypass, geen Steam-stub uitpakken/patchen, geen keygen, geen cracked/no-CD exe). Alleen de officiële retail-exe (SHA-256-check) wordt in LAN-modus gestart; de CD-key wordt nooit gelogd of verstuurd. Alleen de prelauncher mag de eigen key van de speler bewaren (5 vakjes in de PLAY-tab, DPAPI-versleuteld in My Games) en hem als `codkey` in het register zetten, precies waar het stock-spel hem na zijn eigen prompt bewaart (Peter, 2026-12-11; `docs\PRELAUNCHER.md` "CD key"); uploads filteren de key zelf eruit. Details: `docs\LAUNCHER.md` "Play modes", `docs\STEAM.md`.
- Geen third-party mods meegeleverd. Geen anti-cheat (PunkBuster valt weg).
- Spelbestanden (iwd's, exe's, dll's van Activision) komen NOOIT in git of in een publieke release.
  De publieke repo + auto-update bevatten alleen de mod/patch-DLL en launcher; de complete 1-exe build is privé
  (voor vrienden die CoD2 zelf bezitten). `.gitignore` bewaakt dit.
- Mod-state (config, saves, Steam-instellingen) in `%USERPROFILE%\Documents\My Games\CoD2-Online\`.

## Releases

Rolverdeling (Peter, 2026-12-11):

- **Feature/bouw-threads en sub-agents** werken op een eigen branch, testen op de achtergrond en openen een PR naar `main`. Ze pushen nooit direct naar `main`, mergen geen PR's, maken geen tags of GitHub-releases en uploaden geen release-assets. In de PR staat wat getest is en of er een nieuwe privé-exe nodig is.
- **De release manager** (één vaste thread, "Releases beheren als release manager"; werkinstructie `.claude/agents/release-agent.md`, procedure `docs\RELEASING.md`) is de enige die PR's merget, `VERSION`/prelauncher-versie bumpt, tagt, `gh release create`/`gh release upload` doet en de assets verifieert.
- **Akkoord (Peter, 2026-12-11):** alles wat de coordinator bij de release manager neerlegt mag de release manager mergen en releasen zonder verder akkoord; de coordinator doet de QA-checks. Wat niet via de coordinator komt, eerst aan Peter vragen.
- **Releasenotes (Peter, 2026-12-13):** alleen Engels, eerst wat er voor de speler verandert (New/Changed/Fixed, één korte regel per wijziging), builddetails daaronder. TwoFly toont ze als platte tekst onder "What's new". Format: `docs\RELEASING.md` "Release notes".
- De coordinator start threads en communiceert; hij merget en releaset ook niet zelf.

## Taken uit de gamesdev-tracker (Peter, 2026-12-11)

- Alle taken voor Peters games staan als issues in de privérepo `patatties/gamesdev-tracker`. Elk issue heeft een label per game; voor deze repo is dat `cod2`. Een label `twofly` betekent dat de vraag van de TwoFly-launcher komt.
- Bij de start van elke sessie: bekijk de open issues met label `cod2` (`gh issue list --repo patatties/gamesdev-tracker --label cod2 --state open`) en pak ze op volgens de regels hierboven: eigen branch, verborgen tests, PR. Mergen en releasen doet alleen de release manager, na de QA van de coordinator.
- Na de release: sluit het issue met een korte uitleg van wat er nu kan (exacte opdrachtregelopties/dvars met een voorbeeld, de versie waarin het zit, en wat afwijkt van het verzoek). Deels klaar: zeg wat af is en wat niet, en laat het issue open.
- Een vraag aan het aanvragende project stel je als comment op het issue. Nooit persoonlijke gegevens in de tracker (Steam-ID's, namen uit logs of screenshots).
## Build

- Toolchain: MSVC 2022 BuildTools, x86 (het spel is 32-bit). `vcvars32.bat` staat in
  `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\`.
- `build.bat` bouwt alles naar `build\mod\` (proxy `mss32.dll` met Steam-module, `patches\*.patch` uit `assets\patches\`;
  dev-only `main\zz_cod2online.iwd` gegenereerd uit de stock iwds van de Steam-install, nooit verscheept;
  `steam_api.dll` uit `third_party\steamworks\`, niet in git). Versie uit `VERSION`.
- `tools\pack\make-full.bat` -> `build\CoD2Online.exe` (privé, bevat spelbestanden; `mss32.dll` van het spel wordt `mss32_orig.dll`; de retail-exe gaat er als `CoD2MP_s_retail.exe` in). De exe update zichzelf in-place (mod én launcher, launcher 0.2.2+, `docs\LAUNCHER.md` "Launcher self-update"); een nieuwe privé-exe is alleen nodig bij een payload-wijziging of een exe ouder dan 0.2.2 (niemand zet na een release nog iets op `W:\` of in OneDrive; Peter krijgt alles via de updater, Peter 2026-12-11).
- Docs: `docs\ARCHITECTURE.md` (hooks, exe-adressen), `docs\FIXES.md`, `docs\STEAM.md`, `docs\LAUNCHER.md`, `docs\PRELAUNCHER.md`.
- Prelauncher (`launcher\prelauncher\`, `CoD2Online-Prelauncher.exe`, Peter 2026-12-11): versies kiezen/vastzetten, server browser/hosten/favorieten,
  debuglogs per sessie in `Documents\My Games\CoD2-Online\logs\`, op verzoek naar Discord. Zelf-update via de release (derde asset).
  De Discord-webhook staat NOOIT in git (publieke repo: Discord trekt hem in): `secrets\discord_webhook.txt` (gitignored) of env `COD2O_DISCORD_WEBHOOK`,
  build zet hem versluierd in de exe (Peter accepteert dat hij eruit te halen is).
- Game-interfaces blijven Engelstalig, ook menu's en de prelauncher (Peter, 2026-12-11).

## Testen

- **HARDE REGEL (Peter, 2026-12-10): tests NOOIT zichtbaar op Peters scherm.** Geen venster op de voorgrond, geen focus, geen geluid, geen muis/toetsenbord. `-UserDesktop` is verboden zonder Peters expliciete toestemming per keer. Visuele tests alleen via de offscreen/no-activate testmodus (`COD2ONLINE_TESTMODE=1`). Lukt een test niet op de achtergrond: niet doen, eerst Peter vragen.
- Automatische tests draaien het spel windowed, zonder geluid, zonder muis/toetsenbord-grab en bij voorkeur
  verborgen/offscreen, of als dedicated server. Nooit fullscreen spelen tijdens achtergrondtests.
- Steam mag voor tests stil gestart worden: `steam.exe -silent` (akkoord Peter); nooit inloggen/uitloggen, Steam laten draaien.
- `tests\run_background_test.ps1`: self-test, steamtest, launcher, dedicated (onzichtbare desktop), lan/lanplay (retail-exe in LAN-modus, `-RetailExe`, geen Steam nodig). De Steam-DRM van CoD2MP_s.exe
  vindt Steam alleen als de Steam-map in PATH staat (launcher en testscript zetten dat; zonder: "Failed to find Steam").
  Direct3D start niet op een onzichtbare desktop; daarom draaien client/sensitivity/widescreen/packed standaard in de
  offscreen testmodus (`COD2ONLINE_TESTMODE=1`, `src\mod\testmode.cpp`; screenshots via `cod2o_screenshot` uit de back buffer).
  `-UserDesktop` weigert zonder `-IAskedPeter`.
- `build\steam\steamtest.exe --online` test lobby maken/zoeken/joinen met echte Steam.