# Your own patches: patches.ini

A cheat overlay or a mod can change words of a game's code. Its patches go
into a file next to the game's `game.ini` on the SD card:

```
/switch/ounce2nx/games/<folder>/patches.ini
```

`<folder>` is the one whose `game.ini` has the game's title ID
(`title_id = 0x...`). Don't write into `game.ini` itself: Ounce2NX replaces it.

The file is read only when the game starts, so a change needs a restart. An
overlay can still switch cheats while you play, if its patches check a switch
in the game's memory.

If everything in the file fits, all patches are used. If anything doesn't, none
are, and the game starts normally. To turn the patches off, rename or delete
the file.

## Example

The numbers are made up:

```
# Infinite rings, by Somebody
module_id = main 0123456789abcdef0123456789abcdef

# leave out the word that takes a ring away
patch = main+0x1a2b30 0x4b010000 0xd503201f keep the rings

# a call of the game goes to your own code, which answers 1
patch = main+0x1a2c00 0x94012f4c bl:cave+0x0 always yes
code = cave+0x0 0x52800020 0xd65f03c0

end
```

## The lines

| Line | What it does |
|---|---|
| `module_id = main <build ID>` | the version of the game the patches are for. Needed |
| `module_id = <module> <build ID>` | the same for another module, optional |
| `patch = <module>+0x<offset> 0x<old word> 0x<new word> [note]` | replaces one 32-bit word |
| `patch = <module>+0x<offset> 0x<old word> b:<module>+0x<offset> [note]` | makes the word a branch there, `bl:` for a call |
| `code = cave+0x<offset> <word> [<word> ...]` | up to 16 words of your own code, each `0x<hex>`, `b:` or `bl:` |
| `end` | the last line. Needed |
| `# ...` | a comment, on a line of its own |

- **Modules:** `main`, `rtld`, `sdk` and `subsdk0` to `subsdk9`. Modules a game
  loads later (`nro`) can't be patched.
- **Build ID:** `logs/last.log` in the game's folder has it, in the line
  `main     build ...`. The first 16 digits are enough. Each update of a game
  has its own.
- **Offsets** count from the start of the module and are a multiple of 4.
- **Old word:** the word in the game's dump.
- **What can change:** code and read-only data, not writable data.

## Your own code

`cave` is an empty area for code that doesn't fit in place. It belongs to this
file alone and always starts at `cave+0x0`. It can't be written while the game
runs, so it can't hold variables. The code runs on the Switch 1's processor: no
pointer authentication, no `ldadd` or `cas`, no system calls.

| Limit | |
|---|---|
| `patch` lines | 512 |
| branches in all `code` lines | 128 |
| own code | 16 KiB |
| the file | 256 KiB |

## Is it in use?

`last.log` says so in one line:

```
patches.ini: in use, 4 word(s); its own area has 0x8 bytes
```

or why not:

```
patches.ini: skipped, the game starts without it: line 2: it is for another version of the game (main has another build ID)
```

| The log says | What to do |
|---|---|
| `it does not close with an 'end' line` | the file was cut short, or `end` is missing |
| `it is for another version of the game` | the patches need a file for your version |
| `... holds 0x..., not 0x...` | the old word is not what the game has there |
| `Ounce2NX uses ... itself` | Ounce2NX changes that word too, so patch another place |
| `... is an instruction the Switch 1 cannot run as it is` | use other instructions |

Updates and new copies of the game leave the file alone. **Remove all files**
in the settings app deletes it, **Delete Software** in the HOME menu doesn't.
