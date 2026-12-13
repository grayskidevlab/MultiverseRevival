# Two-player LAN co-op

This experimental desktop mode connects a host and one guest. Both computers need a build with the same LAN protocol. Use your own Graphics Pack for the styles you normally play. Hosting starts off every time you launch the game.

## Start a game with Windows hosting and a Mac joining

1. Connect both computers to the same trusted home network. Open the LAN build on each computer. Set different player names in **Options → Online → Profile** so you can identify both players.
2. **Windows** — Start a short level through normal play. Press **F9**, select **Enable host**, and press **Enter**. Keep the level running. You can also enable hosting from **Options → Online → LAN multiplayer** before you start a level.
3. **Mac** — From the title screen press **F9** (**Fn + F9** on some keyboards), or open **Levels → Online → LAN games**. Allow local network access if prompted. Under **On this network**, select the Windows player's name and level with **Down**, then press **Return** on the **Join 1/2** row. The first row enables hosting on the Mac.
4. **Both players** — Move and jump independently. Look for a gold **1** and a blue **2** above the characters. The host leads the camera and takes both players through doors and pipes. A guest who falls behind or into a pit rejoins the host.

Either computer can host. LAN discovery runs locally and works independently of **Test connection** and the Discord level server.

Joining receives a validated copy of the level in memory. **F6** on the guest saves a separate copy in My Levels. The game uses its existing level-code format with embedded art and sub-stages. The transfer excludes the Graphics Pack, separate style packs, external files and user settings. A matching level is reused during reconnection while the LAN browser stays open. This uses the normal level-code limits of 4 MiB encoded and 16 MiB unpacked.

## During play

- The stage shares its clock, score, lives, coin counter and world. Shop earnings follow the existing local rules. Qualifying pickups credit the collector's profile. The other player's balance and purchases stay private. Adventure progression and the map shop belong to the host's save.
- Press **Esc** or **Start** for **Resume** and **Leave LAN game**. The host pauses the shared stage. The guest's menu stops their controls while the host keeps playing.
- At an individual goal, the first finisher can **Spectate** or **Leave LAN game**. If the host finishes first, the guest takes over the camera and lead controls. Press **Esc** while watching to return to the choice.
- After the clear sequence, choose **Replay** or **Leave LAN game**. A vote is counted once per player. Both players must vote to restart. The new round resets the vote count.
- A guest leaving returns to the browser and frees their slot. When the host leaves or stops hosting, the guest returns to LAN games. Opening the host's LAN panel with **F9** also lets them disconnect their guest or stop hosting.
- The host can move between levels without making a new room. The guest waits during non-gameplay screens. Clear checks stay single-player.

## If the Mac keeps looking for games

- Keep the Windows level active. The host stops advertising while paused, in menus or running a clear check. The browser checks for games about once a second. **Full 2/2** means someone has already joined.
- On a trusted home network, check that Windows uses the **Private** network profile. In Windows Security, allow the exact game executable you launched through the firewall for private networks. A rule for a different build folder may point to a different executable.
- On Macs with a **Local Network** panel, open **System Settings → Privacy & Security → Local Network** and allow Multiverse Revival. Check that neither device is on an isolated guest network. If a VPN routes local traffic away from Wi-Fi, try again with the VPN disconnected.

## Connection and platform notes

The browser sends IPv4 discovery queries on directly connected private subnets and loopback. The host uses UDP and TCP port 41761. No account or external server is required. Play on a trusted network. Anyone on the same supported subnet can see a running room and join an open slot. The session has no password or encryption. Allow the game local network access on macOS and private-network access in the Windows firewall. Avoid guest Wi-Fi that isolates devices. Port forwarding is unnecessary.

The host simulates both players. The guest sends controls and receives the game's tagged viewport (up to 640 × 360, roughly 30 frames per second) and game audio. No desktop or microphone is captured. A slow host or congested Wi-Fi can add delay. The second player uses the basic character movement, collisions, block hits, pickups and enemy stomps. Special forms, advanced objects, progression and shared transitions use the lead player's game logic. The guest has no separate camera. Some scripted endings may complete for the team.

The desktop backends use Winsock on Windows and POSIX sockets on macOS and Linux. Mobile and console ports keep their existing menus. Real two-device tests are still needed, especially Windows to macOS and networks with multiple adapters.

## Verify a build

From the repository root with a configured CMake build directory, run

```sh
cmake --build build --target MultiverseRevival mvr_lan_tests
./build/mvr_lan_tests
```

Use the corresponding executable path on Windows or a multi-configuration build. The test uses loopback only, SDL's dummy video driver and the repository's built-in stages. It needs port 41761 free. It checks real discovery and connection traffic, content validation and reuse, input, picture and sound transport, movement, a door, Shop credit, both finish orders, replay voting, capacity and cleanup.

For a full two-process test on Windows, run these commands separately, with no other room open. Each run creates isolated test profiles, logs and screenshots beside the executable in a new `lan-test-*` folder. The game and pack must be on the same volume for the pack hard links.

```powershell
python tests/lan_walk.py build/MultiverseRevival.exe build/MultiverseRevival.pak
python tests/lan_walk.py build/MultiverseRevival.exe build/MultiverseRevival.pak --host-first
```

The test uses the built-in virtual controller and limits LAN traffic to loopback with `MVR_LAN_LOOPBACK_ONLY`. It checks both finish orders, the guest's saved file, the separate Shop balances, replay voting, and the return to LAN games when the host leaves.

## Two-device test checklist

- Host a custom level missing on the guest. Check that the room shows the right title and details, the guest joins without manually copying a file, and **F6** saves a copy in My Levels.
- Check both name tags, movement, game audio and a shared door or pipe transition. Collect a 10-coin pickup with one player and check that only the collector's Shop balance rises.
- Finish once in each order. Check that the first finisher can spectate, one replay vote waits and two restart the level.
- Have the guest leave through the pause menu and rejoin. Then have the host leave and check that the Mac returns to LAN games. Also try disconnecting during a level transfer.
