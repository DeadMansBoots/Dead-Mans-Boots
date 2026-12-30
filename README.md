# Dead Man's Boots

Dead Man's Boots (DMB) is a modern engine for playing Heroes of Might and Magic III. You bring your own copy of the game; DMB's launcher sets it up, installs and updates mods, and starts it. DMB keeps its own settings, saves and mods, apart from any other Heroes III engine you have installed.

In DMB, mods can change the game's interface as well as its content, and DMB's own mod catalog offers mods made for DMB beside the community's. A mod that carries program code runs only when the catalog vouches for that exact code.

## Download

Windows installers are on the [Releases](https://github.com/DeadMansBoots/Dead-Mans-Boots/releases) page. DMB does not include the game itself: you need your own copy of Heroes of Might and Magic III, and the launcher asks for its files the first time it starts. If you already play VCMI, it offers to copy your setup across, and leaves the original untouched.

The installer is not signed yet, so Windows may say it protected your PC. Choose More info, then Run anyway.

## Known problems and in construction

Built is approximate: how much of the feature exists and has been seen working in a real game. The current download is beta 19.15, a test build for playtesting.

In beta 19.15:

| Feature | Status | Built |
| --- | --- | --- |
| Installer, updates and the update notice | Working | 80% |
| Turn progress bars that show how far each player's turn is | Working | 80% |
| Folding the turn progress bars with a button, and showing chosen players' bars | Working | 80% |
| Each player's time left on their own turn bar, and the other players' times in a box under the bars | Partly built | 70% |
| Any color for any seat, in the lobby and in the game's windows, and a Seat Settings window for every seat, player or computer | Partly built | 80% |
| A team for each seat, picked in Seat Settings | Partly built | 70% |
| Starting bonuses for each seat on one Bonuses page | Partly built | 60% |
| Creature dwellings on the map that offer the basic and the upgraded creature (Extra Options) | Working | 80% |
| Objects drawn in the right order (a hedge no longer covers a tent, a building no longer hides behind a glacier) | Partly built | 80% |
| A picture in the random map lobby of the map your settings will make, full screen with a click, the underground one arrow away | Partly built | 60% |
| Brown leather around the menus and loading screens | Working | 90% |
| Loading text clear of the bar's gold ornament | Working | 90% |
| Mod catalog and mod list in the launcher, with the check for mods that need a newer game version | Working | 80% |
| "Install Anyway" for a mod version that needs a newer game version (installed and left switched off) | Partly built | 60% |
| Random maps made by OmniMapGen when you press Begin, with no time limit and a Cancel button | Working | 80% |
| The map template panel: one scrolling page, full-width pictures of the map the generator makes for each template, full-screen view | Partly built | 60% |
| The Water layout choice: the list of layouts beside the chosen one's picture and description | Working | 80% |
| The Scenario Description shows the chosen template's own description | Working | 90% |
| Random water content: the water amount shows the range it is drawn from | Partly built | 50% |
| A failed update says why above the "Try Again" button | Working | 90% |
| Chat with All, Team and Spectators channels, each player's lines in their color | Partly built | 70% |
| The chat saved with your game, back when the game is loaded, for the host and the guests | Partly built | 70% |
| Watching a game without a seat (Pause, Step, Speed, Battles), the same for everybody who watches | Partly built | 70% |
| Music in a watched game | Partly built | 40% |
| Gameplay data recording to a folder on your PC | Partly built | 60% |
| A Game Colors page in the launcher, with a preview of the menus, Seat Settings, the hot seat window and the campaign list among them | Partly built | 70% |
| "Retry" for mods that could not be downloaded | Working | 80% |
| Dark and gold look, the game's own lettering in the launcher, bigger map sizes | Partly built | 60% |
| Letting people join a running game, and coming back after a dropped connection | Partly built | 70% |
| Coming back to your seat after a crash or a restart of the PC | Partly built | 70% |
| The host decides whether a dropped player's seat waits, the computer plays it, or it is left inactive | Working | 80% |
| A Host Controls window: who plays which seat, and a seat for somebody who watches | Partly built | 70% |
| Reporting a problem from inside the game (F12) | Partly built | 60% |
| A computer player and difficulty for each seat (the computer players that come with the game), and a computer player from a mod that cannot load says why | Partly built | 70% |
| Telling a joining player which content or mods differ from the host's | Partly built | 50% |
| Looking into every player's kingdom while watching: resources, towns, armies | Partly built | 60% |
| The gold buttons in the game and the launcher in the lobby BEGIN button's own gold, with its grain | Working | 80% |
| Each computer seat named after the computer player that plays it, and a seat's lobby windows in its player's color | Partly built | 70% |
| A Template position on almost every map generator slider, and Reset hands the settings back to the template (OmniMapGen 0.3.37 or newer) | Partly built | 60% |
| Map generator controls that do nothing on the chosen layout grayed, with what they will do once built on right-click (OmniMapGen 0.3.37 or newer) | Partly built | 50% |
| The underground made like a second overworld, a tick on the Underground page (OmniMapGen 0.3.37 or newer) | Partly built | 50% |
| Special buildings from the original maps: Template, Random, Off or On, and how many (OmniMapGen 0.3.37 or newer) | Partly built | 50% |

Known problems in beta 19.15: With OmniAI 0.2.4 closing the game during its turn can, rarely, take up to 20 seconds; with OmniAI 0.2.3 about one time in four takes 10 to 30 seconds or longer. Players with older and newer files of the same mods were tried together without a difference, but not in a long game: get the same files if the game tells you that yours differ. A seat's own hero name, hero portrait and town name are switched off for now. Not yet shown working: the turn time on the bars in a battle, in a hot-seat game and for someone watching. The picture of the map your settings will make needs OmniMapGen 0.3.34 or newer, and OmniMapGen 0.3.36 or newer to color each region by its terrain and to show the underground's cave floor with the solid rock left empty; older versions color regions by their kind and fill the underground. The picture shows what your settings make, not the exact map you get when you press Begin, and it leaves out portals, underground passages and neutral towns. The Random water content's range needs OmniMapGen 0.3.36 or newer to draw the amount from it. The newer map generator settings need OmniMapGen 0.3.37 or later; without it they are not there. Not yet shown working: scrolling the template panel. After going back to the older version of a mod you installed anyway, switch the mod on again in the mod list. Not yet shown in a game: chat lines from several players at once in their own colors (seen for one player so far); resizing the chat by dragging it; the brown leather behind a campaign's opening screen and behind a loading screen started by loading a save during a game.

Next version, not in beta 19.15:

| Feature | Status | Built |
| --- | --- | --- |
| The first redrawn interface, with the original look kept as an option | In construction | 10% |
| "Restrict all settings to original template preferences" for map templates | In construction | 0% |
| The host's full mod list compared with each joining player's, naming every difference | In construction | 0% |
| Typing a number where you choose an amount | In construction | 0% |
| A Diplomacy screen | In construction | 0% |

A feature counts as built only once it has been seen working in a real game. Some 0% rows have code written but not yet seen working.

## What DMB adds to VCMI

- Compatibility for mods that change the game's interface, on top of the VCMI layer, installed and updated from the launcher like any other mod. A mod that brings code runs only when DMB's mod catalog vouches for that exact code.
- Its own mod catalog, [DMB-Mods-Repository](https://github.com/DeadMansBoots/DMB-Mods-Repository): VCMI's mods, plus mods made for DMB, all installed from the launcher.
- Its own user folder, `Documents\My Games\Dead Man's Boots`, so DMB and VCMI never share settings, saves or mods. Earlier versions called it `Documents\My Games\DMB`; the installer and the game move that folder to the new name, once they have checked DMB made it.
- A launcher in the game's leather, or dark, with the game's own buttons.
- A notice in the launcher when a new release is out.

## Bugs and ideas

Use the forms on the [Issues](https://github.com/DeadMansBoots/Dead-Mans-Boots/issues/new/choose) page. The launcher's help page links there, and it can export your logs to attach.

## Mods

Every mod lives in its own repository, wherever its author keeps it, and DMB's own team works the same way: [OmniAI](https://github.com/Renegade1993/OmniAI) and [OmniMapGen](https://github.com/Renegade1993/OmniMapGen) have pages of their own. To list a mod in DMB's launcher, open a pull request that adds its entry to [DMB-Mods-Repository](https://github.com/DeadMansBoots/DMB-Mods-Repository/tree/main/entries).

## Building from source

The `dmb` branch holds DMB's changes on top of VCMI 1.7.5, and it builds the way VCMI does: see VCMI's [Windows build guide](docs/developers/Building_Windows.md) and the other guides beside it. VCMI's own readme is still in [docs](docs/Readme.md).

## Credits and license

DMB is VCMI with changes, and VCMI's authors wrote nearly all of it: see [VCMI on GitHub](https://github.com/vcmi/vcmi) and [vcmi.eu](https://vcmi.eu/). Like VCMI, DMB is free software under the GNU General Public License, version 2 or later: see [license.txt](license.txt). DMB is not affiliated with the owners of Heroes of Might and Magic III.
