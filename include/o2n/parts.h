#pragma once

/*
 * In O2N_PACKED_DIR of a packed title's Control part, beside O2N_BUILT_NAME:
 * what the game's shader pack, movies and menu pictures are made of, for the
 * settings app, which says when one is worth making again on the computer
 * (src/settings/parts.hpp). Written by scripts/pack-game.py, with the lines
 * scripts/o2n_parts.py describes. Update title leaves the parts as they are,
 * and this file with them. A title built before O2N 0.1.8 has none and gets
 * "before = <the version that built it>" then.
 */
#define O2N_PARTS_NAME "parts.ini"
