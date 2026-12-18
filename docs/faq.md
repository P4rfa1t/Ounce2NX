# FAQ

### How does it work?

The game's own code runs directly on the Switch 1 CPU. Ounce2NX fills in
what the Switch 1 is missing: a few newer CPU instructions, some system
calls and services, and the graphics.

### Which games work?

The [public profiles](../games/) include Pokopia, Mario Tennis Fever,
Fast Fusion, Mewgenics (experimental), Donkey Kong Bananza (experimental, requires overclocking)
and Fire Emblem: Fortune's Weave. Persona 3 Reload has also
run on Switch 1 with a local profile. See the [hardware results](../README.md#switch-1-hardware-results)
for tested scenes, frame rates and the current stopping point.

### Does it work on stock firmware?

No. Each game is installed as an unsigned NSP, which needs Atmosphère with
signature patches.

### Why do I need my console's keys?

Console keys are used to pack the title (NSP) on your PC. Encrypted
Unreal archives use a separate [local key file](profile.md#localini).
Never share your keyset.

### Why does building the shader pack take so long?

Every shader of the game is translated and compiled for the Switch 1 GPU on
your PC, once per game and update. How long that takes depends on the game
and your PC. A build that stops continues where it stopped.

### The screen stays black.

The console has no shader pack for the game yet. Build it and copy it to the
console.

### The game shows the wrong icon, name or version on the home screen.

The home screen caches them, even across a reinstall. Open the **Ounce2NX**
app from the homebrew menu, go to **System**, **HOME menu cache**, press
**Check cache**, empty the cache and restart the console.

### Does it run docked?

Docked play remains unverified. Output size depends on the game and
settings. The Persona test scaled a 960×540 scene to 1920×1080.
The **Console mode** setting selects the mode reported to the game.

### What is the Ounce2NX app in the homebrew menu for?

It changes each game's settings. It does not start games: each game starts
from the home screen as its own title.

### Does it run on Windows?

In WSL2 with Ubuntu: see the [README](../README.md#windows-wsl2).

### How do I report a problem?

Logs are on by default. If **Log detail** in the game's
**Troubleshooting** settings says **Off**, set it to **Normal** (settings
saved by an older version keep it off). Play until the problem shows, then
fetch the logs (**Console**, fetch logs in the desktop app, or
`sdftp.py pull-logs`). Share `last.log`, never game files.

### Does it support piracy?

No. Use only dumps of games you own, on a console you own. Ounce2NX ships no
keys, no game files and no download links.
