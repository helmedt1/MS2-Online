MS2Online - online co-op for Mortal Shell 2
Version 0.1.7-alpha-test12 (EARLY ALPHA - expect bugs and desyncs)
For the game update of November 16, 2026 - versions before 0.1.5-alpha do not work with it.
Both players need the same version of the mod.

BACK UP YOUR SAVES FIRST
%LOCALAPPDATA%\MortalShell2\Saved\SaveGames  (copy the whole folder somewhere safe)

INSTALL
1. Close the game.
2. Open the game folder: Steam -> Mortal Shell 2 -> Manage -> Browse local files.
   Then go to MortalShell2\Binaries\
3. Copy the Win64 folder from this archive into Binaries, replacing files
   (this adds dwmapi.dll and the ue4ss folder; game files are not changed).
   UE4SS is included. If you already use UE4SS, copy only ue4ss\Mods\MS2Online
   and add the line "MS2Online : 1" to ue4ss\Mods\mods.txt (above "Keybinds : 1").
   To uninstall: delete dwmapi.dll and the ue4ss folder from Win64.

PLAYING TOGETHER
- Both players need this mod, the same game version, and must be Steam friends.
  Launch the game through Steam.
- Host: main menu -> CO-OP (EXPERIMENTAL) -> first button (host), pick a save.
- Guest: once the host is in the world -> CO-OP (EXPERIMENTAL) -> second button (join), pick a save.
  The mod finds the host among your Steam friends who are in the game (up to 10 seconds),
  then brings you to the host.
- Or join through Steam: while the host is hosting, click "Join Game" next to them in your Steam
  friends list (or accept their invite from the Steam overlay). In the main menu the mod opens
  save selection for you; if you are already in the world, you are moved to the host right away.
- If the host is not found: in ue4ss\Mods\MS2Online\config.txt set JoinAddress=steam:<host SteamID64>
  (17 digits; the host sees it in their log, the line containing "steam:").

RULES OF THE WORLD
- The host's world is the real one: enemies are controlled by the host.
- Resting at a campfire happens together: both players must use the same campfire.
- If you die while your partner is alive, you spectate them and come back when they rest at a campfire.
  If both die, both respawn normally.
- If the host leaves, the guest returns to their own last campfire.
- Co-op is harder: while a guest is in the host's world, enemies have +50% health and one more enemy
  can attack each player at once. The host can change this in config.txt:
  CoopEnemyHealth (percent, 100 = normal) and CoopTickets (0 = normal).
- Loot is personal: items are not shared.
- The story is shared: the host's story cutscenes also play for the guest (and count in the guest's save).
  A guest who is dead at that moment sees the cutscene after coming back. Skipping a cutscene is a vote:
  it is skipped for everyone once every living player has pressed skip.
- Doors, levers, campfires (lighting and cleansing) and breakable objects (barrels, carts) are synced.
  Pressure plates are not synced yet.
- Bosses are only partly supported: expect problems.
- Shell abilities that affect enemies without a hit (marks, stuns, clones, decoys) work only in your own world.

DISCORD STATUS
Your Discord profile shows that you play MS2Online (solo or co-op, host or guest, player count, session time;
no player names). To turn it off: DiscordPresence=0 in ue4ss\Mods\MS2Online\config.txt.

HOTKEYS (game window focused)
F2 - co-op menu in your world. For invasion testing, keep one world open and select INVADE on the other PC.
This build sets a minimum power range of 4000 for invasions and 2000 for summon signs. To summon, only the helper places a sign.
Ctrl+F5 - host, Ctrl+F6 - join, Ctrl+F7 - leave the session, Ctrl+F8 - status to the log,
Ctrl+F9 - guest: teleport to the host.

REPORTING BUGS
Discord: https://discord.gg/7s3sEGCMpE  (open a post in #bug-reports, attach the logs;
find co-op partners in #looking-for-coop)
Please send the log from both players (after closing the game):
Binaries\Win64\ue4ss\Mods\MS2Online\native\MS2OnlineNative.log
(if it is not there: %LOCALAPPDATA%\MS2Online\MS2OnlineNative.log)
and describe what happened and roughly when.

PERMISSIONS
Please do not reupload this mod or modified versions of it anywhere without permission.
Official page: https://www.nexusmods.com/mortalshell2/mods/617
