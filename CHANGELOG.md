# Changes

What each release fixes, adds, improves or removes. The release workflow puts
a version's list into its release notes (`scripts/release-notes.sh`).

## Unreleased

Rebuild the runtime and recompile existing shader packs with the updated
`o2n-uam`. Refresh or remove an older `shaders.fix.pack` when installing
the rebuilt pack.

### Fixed

- The Maxwell `ISCADD.PO` lowering in `o2n-uam` now preserves the sign of
  integer products by negative constants near powers of two. The compiler
  change invalidates cached shader modules. Embedded upscaler and image-store
  self-test shaders rebuild when the patched compiler changes.
- Fragment `imageStore` works in draws without color or depth attachments.
  The runtime binds a null color target and writes back pending graphics
  image stores before dependent work. Boot readbacks cover array layers,
  primitive IDs and signed vertex remainders.
- Switch 1 hardware testing verified the indoor and dungeon SSAO lighting
  fix in Fire Emblem: Fortune's Weave, including Obelisk Sanctuary.

## 0.1.4

Build your titles again for this version.

### New

- Experimental Fire Emblem: Fortune's Weave profile for Update 1.1.1.
  It includes live dynamic resolution, shadow map sizing, shadow filter
  and Performance lighting options, character shadow atlas scaling, a
  contact-shadow toggle and a camera jitter patch.
- SMAA 1x scene anti-aliasing and single-pass SGSR 1, NIS and Bicubic
  upscaling alongside Bilinear + sharpening, FSR 1 and Bilinear.
- Offline BNTX mip trimming for standalone Switch 2 and Switch 1
  `.bntx` and `.bntx.zst` archives. The split RomFS image packer accepts
  `--override` directories with replacement files.
- Shader extraction from KPKA v4 and Unreal Engine v11 Pak archives,
  native bindless UBO sampler translation and a standalone host ZBIC
  decoder (`o2n_zbic`).

### Fixed

- Game wrappers inherit the console language by filling all supported
  NACP language slots.
- The `o2n-uam` `CFGIterator` preserves the epilogue on early returns.
- The runtime removes startup display flashes and uses the native VP9
  bridge to supply decoded frames to game textures.
- Runtime `texture_size` mip cuts now apply only to power-of-two textures.

### Changed

- Large `svcMapPhysicalMemory` allocations are backed on demand. The
  runtime reserves 16 MiB for fault remaps, triggers reclaim below 64 MiB
  and can top up a reclaim with finalized-pool data while protecting
  reused backing.
- Oversized 4K display targets start at 720p and promote automatically
  when needed. The texture-size cap can go down to 256 pixels, and
  profiles can use up to 256 shader-swap slots.
- Faster movie re-encoding with speed controls, split RomFS image support
  and improvements to the Windows portable bundle and WPD MTP transfers.

## 0.1.3

Build your titles again for this version.

### New

- FXAA for games that use DLSS. The Switch 1 can't run DLSS, so the
  runtime replaces it with a plain upscale, and these games had no
  anti-aliasing. A game's profile can now turn on the runtime's FXAA
  there, as an Anti-aliasing setting.
- Fast Fusion: new setting **Anti-aliasing**, with Forced FXAA (the
  default) or Off.
- New render resolutions 704x396, 576x324 and 448x252, also for Lowest
  resolution.
- Settings app: **Reset to defaults** on each game's page.
- Remove a game's files from the SD card, or uninstall it, from the
  settings app or the desktop app.
- Each game keeps its own logs.

### Fixed

- Mario Tennis: **Forced FXAA** now stays on when the resolution drops.
  **Off** turns FXAA off everywhere.
- Continuing a stopped shader build no longer translates every shader
  again.

### Changed

- New defaults: Lowest resolution 704x396 in all three games, and
  Upscaling Bilinear + sharpening in Mario Tennis and Pokopia. They apply
  to a new install or after **Reset to defaults**.
- The desktop app asks you to build a title again only when the
  runtime's code changed, not after every update.
- The desktop app says when a shader pack you picked yourself needs
  building again.

## 0.1.2

### Fixed

- Some shaders drew wrong in every game. In Fast Fusion the desert track
  covered the race track.

### New

- Building a shader pack again after an update builds only the shaders
  that changed.
- New setting **Rebuilds**: write the whole pack again, or only a small fix
  pack.

### Removed

- Fast Fusion: the Parallax depth setting.

## 0.1.1

### Fixed

- Fast Fusion: a crash after a race.

## 0.1.0

- First release.
