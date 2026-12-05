![MS2 Online](docs/nexus/logo.png)

# MS2Online

Online co-op for **Mortal Shell 2** in the spirit of Dark Souls: each player stays in their own world, the host's
world is authoritative (enemies, damage, deaths), and the guest fights alongside the host as a phantom.

**Status: 0.1.7-alpha-test12** — early public alpha. Download and install instructions: Nexus Mods page (see Releases).

## What works
- Host + guest over Steam P2P (ISteamNetworkingMessages, no port forwarding); the guest finds the host among
  Steam friends in the game via rich presence. UDP transport for testing two game copies on one PC.
- Enemy sync (spawns, movement, montages, health, deaths), damage both ways, parries and ripostes, grabs.
- Shared campfire rest, death with spectating and return, partner panel.
- Partner appearance: shells, skins, true-form clothing and masks, weapons. Projectiles (visual), Grisha.

Not synced yet: bosses, doors and other world state. Loot is personal.

## How it works
- `mod/ue4ss/Mods/MS2Online` — small Lua part for UE4SS: enables the hidden CO-OP menu button, forwards its commands
  to the DLL and loads the DLL on the game thread.
- `native/MS2OnlineNative` — C++ DLL with all the logic. Hooks `UObject::ProcessEvent` (game-thread tick, commands)
  and the hit payload function (damage).
  - `net/` — game-independent network core: transports (UDP, Steam, simulated bad network), packet format,
    `Session` (star topology host + up to 3 guests, handshake, reliable ordered delivery, ping, timeouts, bundling).
    Tests: `build.cmd test` (`tests/NetTest.cpp`).
  - `game/` — game sync: phantoms (`Puppet`), enemies (`Enemies`), hits, effects, allies, rest/death rules.

Code comments and the log are in Russian.

## Building
Requirements: Visual Studio 2026 (MSVC), an SDK dump of the game made with
[Dumper-7](https://github.com/Encryqed/Dumper-7) placed in `dump/Dumper-7/5.6.1` (not in the repo),
MinHook, Steamworks SDK headers. Paths are set in `native/MS2OnlineNative/build.cmd`.

- `native/MS2OnlineNative/build.cmd` → `build/MS2OnlineNative.dll`
- `tools/install.ps1` — install into the local game; `tools/package.ps1` — release archive (UE4SS + mod).

After a game patch the SDK dump must be regenerated (the `ProcessEvent` offset moves).

## Credits
[UE4SS](https://github.com/UE4SS-RE/RE-UE4SS) (MIT), [Dumper-7](https://github.com/Encryqed/Dumper-7),
[MinHook](https://github.com/TsudaKageyu/minhook), Steamworks SDK.
Developed with Claude (Anthropic) as a coding assistant.

## License
MIT — see [LICENSE](LICENSE).
