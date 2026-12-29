# The desktop app

The desktop app turns your game dump into a title and puts it on the
console. It brings everything it needs.

## Start the app

- **Linux**: make `Ounce2NX-x86_64.AppImage` executable
  (`chmod +x Ounce2NX-x86_64.AppImage`) and start it. It needs Ubuntu 22.04
  or something newer, and FUSE. Without FUSE, start it with
  `--appimage-extract-and-run`.
- **Windows 10 and 11**: unpack the whole zip and start `Ounce2NX.exe`. If
  Windows warns you, click **More info**, then **Run anyway**.
- **macOS 12 or newer, Apple silicon (beta)**: unpack the zip and move
  `Ounce2NX.app` to Applications. macOS blocks the first start. Open
  **System Settings**, **Privacy & Security** and click **Open Anyway**. On
  macOS 14 and older, right-click the app and choose **Open**.

## Set it up once

- **Setup** shows what is missing and how to get it. Choose your console keys
  here.
- **Console** sets how the app reaches the console: Wi-Fi with an FTP app, a
  USB cable, or the SD card in a card reader. **Test** checks the connection.
- **Settings app** in **Console** copies the **Ounce2NX** app to the console.
  Do this once, over Wi-Fi or with a card reader. Installs and USB copies need
  it.

## A game's steps

Open the game in **Games**. The app shows the step to do next.

1. **Game files**: choose the folder of your dump. **Extract…** makes one from
   a `.nup` file. Your DLC are listed here too: tick the ones you want.
2. **Modules**: only for some games. Build the module dump, install it and
   start it on the console. When the screen says it is done, fetch the
   modules.
3. **Shader pack**: converts the game's shaders. This can take a long time.
   You can stop and continue it.
4. **Movies and pictures**: makes the game's movies and menu pictures smaller,
   so they run well and take less space. They replace the originals in the
   title. Your dump stays as it is.
5. **Frame generation**: optional, only for games that support it. Choose the
   `Lossless.dll` from your own copy of Lossless Scaling 3.2.2 or 3.3.
6. **Title**: builds the title. **Game files** chooses where they go:
   - **In the title** (default): everything is inside the title. Building
     needs free space of about the title's size.
   - **On the SD card**: a small title. The game's files are copied to the
     card.

   When only Ounce2NX changed since the last build, **Build update** makes a
   small update instead of the whole title.
7. **Install**: on the console, open **Ounce2NX** in the homebrew menu, then
   **System**, **Install a title**. In the app, press **Install over USB** or
   **Install over LAN**. On Windows, [assign the driver](#usb) for USB first. The
   old version of the title is removed, your saves stay.

   For LAN, update both the desktop app and the console Settings app. Use a
   trusted network because the connection is unencrypted. Check the sender's
   address and compare the eight characters on the console with the pairing
   code in the desktop activity log. Confirm each expected title on the
   console. Cancel if the address, code or title differs.

   With **Game files** set to **On the SD card** this step is **Copy**. When it
   is done, choose the title on the same page of the console, under **On the SD
   card**.

After an update of Ounce2NX, the app shows which steps to do again.

**Remove files…** in a game's **⋮** menu deletes what the app made for it on
your PC. Your dump stays.

## Updating

On the console, open **Ounce2NX** in the homebrew menu, then **System**:

1. **Update Ounce2NX** downloads the newest version and starts the app again.
   With **Automatic update check** on, the app looks for a new version at every
   start and asks before it updates. It is off by default.
2. **Update titles** brings your installed games to the app's version. For a
   single game, open the game, then **Files**, **Update title**. Game files,
   settings and saves stay as they are.

Updating titles needs the keys of your console on the SD card. In the desktop
app, open **Console** and press **Copy to console** beside **Console keys**. It
copies only the keys an update needs. You can also choose a `prod.keys` that is
already on the card, under **System**, **Console keys**.

You need the computer only when a game says **Rebuild recommended**. Its
**Files** page names the parts: shader pack, movies or menu pictures. Build them
and the title again in the new desktop app, then install the title. If the
shader pack is one of them, the game's new patches also come with that build.

Version 0.1.7.1 and older cannot update themselves. Copy the settings app once
more with the new desktop app: **Console**, **Settings app**.

## The NSP file

A title with the game files in it is one file, `<Game>.nsp`. Installing needs
nothing else.

- **From another computer**: copy the `.nsp` there. In its desktop app, open
  **Console** and choose the file under **Install an NSP file**.
- **With Ounce2NX**: **Install a title** removes the old version for you.
- **With Awoo, DBI or another installer**: give it the same `.nsp`. These can
  leave the old version's data behind, and you lose that space. So if an older
  version is installed, remove it with **Delete Software** first. Your saves
  stay.
- **`<Game> Update.nsp`** only works on top of the full title it was made from.
- **Your other Switch games** install the same way: full games, updates and DLC.
  An update or DLC keeps the game that is installed. Compressed files (`.nsz`)
  are not supported.
- Keep the `.nsp.json` and `.nsp.base` files beside the title. They are small,
  and the desktop app needs them to build updates.

## USB

Installing over USB needs access to the console:

- **Linux**: click **Allow access** in **Setup** once and enter your password.
  If that does not work, run this in a terminal, then connect the cable again:

  ```
  echo 'SUBSYSTEM=="usb", ATTRS{idVendor}=="057e", ATTRS{idProduct}=="3000", MODE="0666"' | sudo tee /etc/udev/rules.d/70-ounce2nx.rules && sudo udevadm control --reload-rules
  ```

- **Windows**: open **Install a title** on the console, connect the cable,
  click **Assign driver** in **Setup** and allow it when Windows asks. This
  assigns Windows' own WinUSB driver to the console, once.
- **macOS**: nothing to set up.

To copy files over USB, open **Ounce2NX** on the console, then **System**,
**Transfer files**. The SD card also shows up in your computer's file manager
while that page is open. Windows needs no driver for this. Linux needs `gio` and
gvfs-mtp. A Mac needs an app such as OpenMTP to show the card. Close it before
you copy with the desktop app.

## Settings

- **Titles**, **Shader packs**, **Work files**: where the app puts things.
- **Threads** and **Memory**: how much of your PC a shader pack build may use.
  Lower **Memory** if a build runs out of it.
- **Best of two**: builds every shader twice and keeps the faster one. Takes
  much longer for a small gain.
- **Rebuilds**: **Full pack** writes the whole shader pack again. **Fix pack**
  writes only what changed, which copies faster.
- **Show experimental games**: games whose support is not finished.

**Activity** shows what the tools did. Addresses, serial numbers and title IDs
are hidden, so you can share it.
