#!/usr/bin/env python3
"""Writes the game.ini of every game profile, as pack-game.py puts it into a
title, for the settings app: Update title gives an installed title the patches
of the app's own version (include/o2n/title_update.h). A file for each version
of a game the profile is made for, named after the title and the game's own
name of that version, which every such game.ini holds:

    <title ID>-<game_version>.ini

It needs no dump, and nothing in it comes from local.ini. Profiles without
a declared game_version cannot match installed title patches and are skipped.

usage: python3 -I scripts/title-inis.py <folder>"""
import contextlib
import io
import os
import re
import shutil
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, "scripts"))
import o2n_profile  # noqa: E402
import sdftp  # noqa: E402

VERSION = re.compile(r"[0-9A-Za-z][0-9A-Za-z._-]{0,46}")  # O2N_GAME_VERSION_MAX


def inis(profile):
    """{file name: bytes} of the profile."""
    out = {}
    folder = os.path.basename(os.path.normpath(profile))
    keep = os.environ.pop(o2n_profile.PIN_ENV, None)
    try:
        with o2n_profile.public_profiles():
            for v in o2n_profile.versions(profile) or [None]:
                if v is not None:
                    os.environ[o2n_profile.PIN_ENV] = "%s:%d" % (folder, v)
                prof = sdftp.read_profile(profile)
                name = prof.get("game_version") or ""
                if not name:
                    print("%s: no game_version; skipping embedded title patches" % profile,
                          file=sys.stderr)
                    continue
                if not VERSION.fullmatch(name):
                    sys.exit("%s: game_version = %s: Update title needs the game's own name of the "
                             "version (docs/profile.md)" % (profile, name))
                file = "%016x-%s.ini" % (prof["title_id"], name)
                if file in out:
                    sys.exit("%s: two versions with game_version = %s" % (profile, name))
                with contextlib.redirect_stdout(io.StringIO()):
                    out[file] = sdftp.ini_text(profile, dump=False)[1]
    finally:
        os.environ.pop(o2n_profile.PIN_ENV, None)
        if keep is not None:
            os.environ[o2n_profile.PIN_ENV] = keep
    return out


def main():
    if len(sys.argv) != 2:
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    to, games = sys.argv[1], os.path.join(REPO, "games")
    out = {}
    for folder in sorted(os.listdir(games)):
        if os.path.isfile(os.path.join(games, folder, o2n_profile.PROFILE_NAME)):
            out.update(inis(os.path.join(games, folder)))
    shutil.rmtree(to, ignore_errors=True)
    os.makedirs(to)
    for name, text in out.items():
        with open(os.path.join(to, name), "wb") as f:
            f.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
