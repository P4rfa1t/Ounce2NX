# FAQ

### How does it work?

The game's own code runs directly on the Switch 1 CPU. Ounce2NX fills in
what the Switch 1 is missing: a few newer CPU instructions, some system
calls and services, and the graphics.

### Which games work?

See the [profile list](../README.md#games) for supported and experimental
games and the [hardware results](../README.md#switch-1-hardware-results)
for the tested versions.

### Does it work on stock firmware?

No. Each game is installed as an unsigned NSP, which needs Atmosphère with
signature patches.

### Why do I need my console's keys?

Console keys are used to pack the title (NSP) on your PC and update titles
on the console. Reading the dump needs no keys. Encrypted Unreal archives
use a separate [local key file](profile.md#localini). Never share your keyset.

### How do I update?

On the Switch, open **Ounce2NX** in the homebrew menu, then **System**. **Update
Ounce2NX** updates the app, **Update titles** your installed games. More in
[Updating](gui.md#updating).

### What does "Rebuild recommended" mean?

The new version makes the game's shader pack, movies or menu pictures
differently. You can keep playing. To get the new ones, build the parts named
under **Files** again in the desktop app, then the title, and install it.

### Why does building the shader pack take so long?

Every shader of the game is translated and compiled for the Switch 1 GPU on
your PC, once per game and update. How long that takes depends on the game
and your PC. A build that stops continues where it stopped.

### The screen stays black.

The game has no shader pack. Build it, then build and install the title
again. With the game files on the SD card, copy the changes instead.

### Why is the title so big?

It holds the whole game: code, data, DLC and shaders. To keep the game's files
on the SD card instead, set **Game files** in the **Title** step to **On the
SD card**.

### Can I install the title with Awoo, DBI or another installer?

Yes, the full title's `.nsp` is all it needs. These installers can leave an
older version's data behind, so remove it with **Delete Software** first. With
**Install a title** in the **Ounce2NX** app you don't need to: it removes the
old version itself. More in [The NSP file](gui.md#the-nsp-file).

### Can I turn DLC on and off?

Yes, in the **Ounce2NX** app on the Switch: open the game, then **Game**. To
add a DLC, tick it in the desktop app, then build and install the title again.

### The game shows the wrong icon, name or version on the home screen.

The home screen keeps the old one. In the **Ounce2NX** app, choose **System**,
then **Refresh HOME menu icons**.

### How do I get frame generation?

It makes extra frames between the game's own, so motion looks smoother. It
is optional, and only Donkey Kong Bananza and Pokopia have it so far. You need
Lossless Scaling 3.2.2 or 3.3:

1. In the desktop app, open the game and choose your `Lossless.dll` in the
  **Frame generation** step.
2. Build and install the title again. With the game files on the SD card, copy
  the changes instead.

It is then on. To change it or turn it off, open the game in the **Ounce2NX**
app on the Switch, then **Graphics**, **Frame generation**.

### Does it run docked?

Docked play remains unverified. Output size depends on the game and
settings. The Persona test scaled a 960×540 scene to 1920×1080.
The **Console mode** setting selects the mode reported to the game.

### What is the Ounce2NX app in the homebrew menu for?

It installs and updates titles and changes each game's settings. It does not
start games: each game starts from the home screen as its own title.

### Is there a version for Windows or Mac?

Yes, for Windows 10 and 11 and for Macs with Apple silicon. See
[Start the app](gui.md#start-the-app).

### How do I report a problem?

Play until the problem shows. Then open **Console** in the desktop app and
fetch the logs. Share `last.log`, never game files. If the game crashed and
you have started it again since, share `crash.log` instead. If there is no
log, set **Advanced**, **Log detail** to **Normal** in the game's settings.

### Does it support piracy?

No. Use only dumps of games you own, on a console you own. Ounce2NX ships no
keys, no game files and no download links.
