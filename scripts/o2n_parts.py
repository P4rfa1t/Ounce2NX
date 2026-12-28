#!/usr/bin/env python3
"""What of a game only a build on the computer makes: the shader pack, the
converted movies and the menu pictures. Update title in the settings app
leaves them as they are, so the app says when one is worth making again
("Rebuild recommended").

It compares two texts of facts, both made here and not written by hand:

- a title's own, ounce2nx/parts.ini beside its icon, written by pack-game.py
  (title_text):

    before = 0.1.7.1        an Ounce2NX before 0.1.8 made the parts without a
                            line: the title does not know more
    uam = <id>              the shader compiler of its pack
    shaders = <words>       o2n_shbuild.py shader_recipe
    calls = <call> ...      the functions its shaders use (glsl_calls)
    movies = 1280x720 30    or none
    pictures = <hash>       or none

- the app's, parts.txt in its RomFS (app_text), for its own version:

    uam <id> <regex>        a later uam compiles a shader of a pack made with
                            this one differently when one of its calls matches
    uam <id> *              it compiles every shader differently
    <title ID> <part> <value>
                            what the game's part is made of now; a line for
                            each version of the game
    <title ID> <part> before <version>
                            for the titles without a line of their own

usage: python3 -I scripts/o2n_parts.py <out>   writes the app's"""
import hashlib
import importlib
import json
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, "scripts"))
import o2n_profile  # noqa: E402

NAME = "parts.ini"  # O2N_PARTS_NAME (include/o2n/parts.h)
PARTS = ("shaders", "movies", "pictures")
# The last version whose titles and shader packs do not say how they were
# made. rebuild lines in a profile are about these and need no new ones.
LAST_WITHOUT = "0.1.7.1"
FIRST_WITH = "0.1.8"
REBUILD = re.compile(r"(%s) (\d+(?:\.\d+)+)" % "|".join(PARTS))


def shbuild():
    """tools/shaders/o2n_shbuild.py, which builds the packs."""
    folder = os.path.join(REPO, "tools", "shaders")
    if folder not in sys.path:
        sys.path.append(folder)
    return importlib.import_module("o2n_shbuild")


def number(version):
    return [int(n) for n in version.split(".")]


def newest_uam():
    with open(shbuild().UAM_CHANGES, encoding="utf-8") as f:
        return json.load(f)["changes"][-1]["id"]


def movies():
    return "%s %s" % (o2n_profile.MOVIE_DEFAULTS["movie_size"],
                      o2n_profile.MOVIE_DEFAULTS["movie_fps"])


def pictures(profile):
    want = o2n_profile.pictures(profile)
    if not want:
        return "none"
    data = json.dumps([sorted(want["files"]), want["table"], o2n_profile.pictures_made(want)])
    return hashlib.sha256(data.encode()).hexdigest()[:8]


def shaders_of(pack, profile):
    """The lines about the shader pack, from its record (shaders.uam.json
    beside it); [] when an Ounce2NX before FIRST_WITH built it."""
    try:
        with open(os.path.join(os.path.dirname(pack), shbuild().UAM_RECORD)) as f:
            record = json.load(f)
        if record.get("shaders"):
            return [("uam", record["uam_id"]), ("shaders", record["shaders"]),
                    ("calls", " ".join(record["calls"]))]
        # A record from before it named the shaders. The rewriting of pixel
        # shaders by a profile's lines came later than that.
        if "shaders" not in record and record["uam_id"] and record["uam_id"] == newest_uam() and \
                not any(shbuild().profile_pixel_lines(profile)):
            return [("uam", record["uam_id"]), ("shaders", shbuild().shader_recipe(profile))]
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        pass
    return []


def title_text(profile, prof, base=None):
    """parts.ini of a title built now with the profile's local paths prof.
    base: for an update, the text of its title, whose movies and menu
    pictures stay ("" when an older Ounce2NX built it)."""
    pack = os.path.expanduser(prof.get("shader_pack") or "")
    out = shaders_of(pack, profile) if pack else [("shaders", "none")]
    if base is None:
        out += [("movies", movies() if prof.get("movie_pack") else "none"),
                ("pictures", pictures(profile) if prof.get("pictures") else "none")]
    else:
        out += [(k, v) for k, _, v in (ln.partition(" = ") for ln in base.splitlines())
                if k in ("movies", "pictures")]
    if not all(any(k == part for k, _ in out) for part in PARTS):
        out.insert(0, ("before", LAST_WITHOUT))
    return "".join("%s = %s\n" % kv for kv in out)


def uam_lines():
    ch = shbuild().UamChanges("", newest_uam())
    out = []
    for old in list(ch.order) + list(ch.also):
        steps = ch.steps(old)
        tests = ["*"] if steps is None else [
            rx.pattern if kind == "glsl" else "*" for rule in steps for kind, rx in rule]
        out += ["uam %s %s" % (old, t) for t in (["*"] if "*" in tests else
                                                 list(dict.fromkeys(tests)))]
    return out


def game_lines(profile):
    keys, old = {}, []
    for at, line in o2n_profile.lines(profile):
        k, v = (s.strip() for s in line.split("=", 1))
        keys[k] = v
        if k == "rebuild":
            m = REBUILD.fullmatch(v)
            if not m or number(m.group(2)) > number(FIRST_WITH):
                sys.exit("%s: rebuild = %s: give one of %s and a version up to %s; later titles "
                         "need no line" % (at, v, ", ".join(PARTS), FIRST_WITH))
            old.append("%s before %s" % m.groups())
    out = []
    folder = os.path.basename(os.path.normpath(profile))
    keep = os.environ.get(o2n_profile.PIN_ENV)
    for v in o2n_profile.versions(profile) or [None]:
        if v is not None:
            os.environ[o2n_profile.PIN_ENV] = "%s:%d" % (folder, v)
        out += ["shaders " + shbuild().shader_recipe(profile), "pictures " + pictures(profile)]
    os.environ.pop(o2n_profile.PIN_ENV, None)
    if keep is not None:
        os.environ[o2n_profile.PIN_ENV] = keep
    out += ["movies " + movies()] + old
    return ["%016x %s" % (int(keys["title_id"], 0), ln) for ln in dict.fromkeys(out)]


def app_text(games=os.path.join(REPO, "games")):
    out = uam_lines()
    for folder in sorted(os.listdir(games)):
        if os.path.isfile(os.path.join(games, folder, o2n_profile.PROFILE_NAME)):
            out += game_lines(os.path.join(games, folder))
    return "".join(ln + "\n" for ln in out)


def main():
    if len(sys.argv) != 2:
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    text = app_text()
    with open(sys.argv[1], "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
