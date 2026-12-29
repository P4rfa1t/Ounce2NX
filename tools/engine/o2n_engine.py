#!/usr/bin/env python3
"""The Ounce2NX engine: every step of making and copying a game's title,
for the desktop app (src/gui) or any other front end. It runs the same code
as the command-line scripts (scripts/pack-game.py, scripts/sdftp.py, ...),
imported, and reports in JSON lines on stdout, one object per line.

usage: o2n_engine.py [--repo DIR] [--via WAY] <command> [args]

Commands:
  hello                       the protocol and this checkout
  doctor                      the tools and inputs each step needs, with how
                              to get a missing one on this system ("path":
                              the file or folder a check is about, also while
                              it is missing: the default place)
  games                       the game profiles in games/
  state <folder>              what is done for one game and the next step
  set-local <folder> key=value ...
                              the paths on this machine for a game
                              (games/<folder>/local.ini: exefs, icon,
                              shader_pack, movie_pack, dlc) and the
                              player's choices (dlc_off: the IDs of the
                              DLC not to copy, separated by spaces;
                              packed: on for a title that carries the
                              game's files, off or empty for the runtime
                              alone); an empty value removes the key
  movies <folder>             re-encode the game's movies larger than
                              1280x720 or faster than 30 fps into its movie
                              pack (tools/host/o2n_movies.py), and make its
                              menu pictures smaller where its profile names
                              them (picture_files; tools/host/
                              o2n_pictures.py)
  movies-check <folder>       whether the game's movie pack holds every
                              movie that needs re-encoding (state's
                              "movies" keeps the answer until the pack,
                              the dump or the tool changes)
  build-nsp <folder> [module-dump | update] [--anyway]
                              build/games/<name>.nsp (scripts/pack-game.py), or
                              <O2N_TITLES>/<name>.nsp, or
                              <O2N_OUTPUT>/titles/<name>.nsp; with packed
                              = on, the title with the game's files (its
                              RomFS staged in O2N_WORK/<folder>/title),
                              after the shader pack. module-dump: the
                              module dump NSP, <name> (module dump).nsp
                              beside it, for the first run of a game that
                              loads modules before they are fetched. update:
                              <name> Update.nsp beside the title with the
                              game's files, a small one with the runtime and
                              what else changed, for the title built last
                              (state's "update" of the title step: "can",
                              and "path" and "size" of the one there). The
                              module dump NSP again (with
                              the game's files, without the shader pack;
                              module_dump_packed, else as packed, which it
                              then writes as module_dump_packed). One with
                              the game's files checks the dump against the
                              profile's record first (dump-check; the cache
                              of the files' SHA-256s in O2N_WORK spares
                              reading files whose size and date are those
                              of their last read): one that differs stops
                              it (error dump_differs) without --anyway
  build-app                   the runtime and the settings app from source
                              (scripts/bootstrap.sh: its checks, borealis,
                              then make app): needs devkitPro; Linux and macOS
  card                        whether the console's SD card can be reached,
                              and which games are on it; when a game's copy
                              record is this card's, parts removed on the
                              console come off it ("dropped"), DLC turned
                              on or off there are taken over and the
                              version the console starts is kept
                              ("followed"; every push does the same first)
  remove <folder> <part>[,<part>...] [--dry-run]
                              delete parts of the game on the card
                              (scripts/sdftp.py rm-game): romfs other dlc
                              code pack fix movies logs settings,
                              other:<version> or dlc:<ID> (one version or
                              DLC), or all; they come off the copy record.
                              The NSPs in install/ stay
  remove-local <folder> <part>[,<part>...] [--dry-run]
                              delete what the app made for the game on this
                              computer: nsp, pack (its own, never one chosen
                              by hand), work (the shader work files), movies
                              (its movie pack), or profile (a removable
                              custom profile only). The dump is preserved.
  push <folder> <what> [--anyway]
                              copy to the card: game, code, ini, nsp, pack,
                              fix, movies, romfs, dlc (scripts/sdftp.py), or
                              changed: each part
                              that is not on the card as it is here now (see
                              "copied" below; parts removed on the console
                              count as not copied); module-dump: changed but
                              the title, and the module dump NSP in the
                              title's place in install/ (a title of the
                              runtime only, before the modules are fetched).
                              The dump's parts a copy takes (code, romfs,
                              DLC) are checked against the profile's record
                              first, as for build-nsp
  install <folder> usb|mtp|lan [module-dump | full]
                              install a packed game's title (packed, built
                              and up to date; its update alone when the
                              console got this build of the title before,
                              full: both anyway) straight into the console,
                              open at Install a title in the settings app,
                              at Install over USB or Install over LAN in Awoo
                              Installer or Tinfoil, or at Run MTP responder
                              in DBI (scripts/o2n_nspinstall.py): nothing goes
                              to the SD card, so a title of 4 GiB or more can
                              go too. usb automatically falls back to DBI MTP
                              when no 057e:3000 USB installer is found. lan
                              sends to the console's address (O2N_FTP_HOST,
                              as for FTP copies). A USB or MTP install that
                              completed, or a LAN one after which it said it
                              is done (its DROP) having read every byte,
                              is recorded as the title's copy ("installed":
                              usb, mtp or lan); neither proves the install:
                              the installer shows on the console whether it
                              worked. module-dump: the module dump NSP
                              instead (the modules step's dump_nsp records
                              it; the copy parts do not change)
  install-file <file.nsp> usb|mtp|lan
                              install any NSP in the same way: one from
                              another computer needs nothing beside it. The
                              title of a game here is recorded as with
                              install, whether it is up to date or not
  pull <folder> modules       the modules the game saved on the card, next
                              to its dump (scripts/sdftp.py pull-modules);
                              then the module dump NSP is deleted
                              (result's removed)
  pull-logs                   each game's logs and crash reports, into
                              private/logs/<time> (scripts/sdftp.py pull-logs)
  push-settings               the settings app, build/Ounce2NX.nro
  push-keys                   the console keys Update title in the settings app
                              needs, out of O2N_KEYS (scripts/sdftp.py
                              push-keys); error no_keys: the file has none
  nup-info <file.nup>         what a NUP container holds (tools/host/o2n_nup.py)
  nup <folder> <file.nup> [<parent>]
                              write the update the profile is made for (each
                              one the NUP holds, for a profile of several
                              updates; the newest is chosen) out
                              of a NUP container as a dump folder,
                              <parent>/<name>/updates/<version>/ (<name>:
                              the file's name without .nup; default
                              <parent>: the file's folder), and choose it
                              as the game's dump. A base game that is the
                              update by its code counts as it; the DLC of
                              the game the
                              NUP holds go to <name>/dlc/<id>/<version>/,
                              where the game's page finds them
  dump-root <folder> <path>   choose the game's dump from its dump folder
                              (base/ and updates/<version>/, each with exefs
                              and romfs): the version the profile is made
                              for (for a profile of several updates: the one
                              chosen now while it passes, else the newest
                              good one; state's dump_choices lists the
                              others); an exefs, updates/<n>, updates or
                              base folder picked means the folder it is in
                              (base, updates/<n> or their exefs of a profile
                              of several updates: that update)
  dump-check <folder>         read every file of the chosen dump again and
                              check each part (exefs, romfs, each DLC that
                              is on) against the profile's record of that
                              version (scripts/o2n_dumprec.py: dump lines
                              with the number of files, the bytes and one
                              SHA-256 of a part; no file names): parts
                              [{part, status ok|differs|missing|unrecorded,
                              text}], differs, checked; error no_record
                              without one. state's dump step has "record":
                              {parts recorded, error}
  dump-record <folder>        write the record of the chosen dump's parts
                              that have none (a DLC added later too) into
                              the profile (profile.ini, or versions/
                              <version>/version.ini); its lines stay as they
                              are (error recorded: every part has one). For
                              whoever makes the profile: the desktop app
                              does not run it
  new-game <path> <name>      create a local profile from a dump folder or NUP.
                              For a NUP, run nup afterwards to extract it.
  adopt-local <checkout>      copy each game's local.ini from another
                              checkout where this one has none, and the
                              profiles made there (pack-game.py new) it lacks
  setup-python                make external/shader-venv (the extractor's
                              Python) from tools/shaders/requirements.txt
  shaders <folder>            build the game's shader pack in the background
                              (extract, translate, compile, pack) in
                              O2N_WORK/<folder> (default: a per-user data
                              folder); it goes on when the front end closes.
                              The pack is written there, or with O2N_OUTPUT
                              set to <O2N_OUTPUT>/packs/<folder>/.
                              O2N_SHADER_JOBS (processes at once),
                              O2N_SHADER_MEM_GIB (memory for compiles) and
                              O2N_SHADER_BEST_OF_TWO=1 (a second version
                              of each shader, the better kept) and
                              O2N_SHADER_FIX_PACK=1 (a rebuild writes only
                              the changed shaders, to shaders.fix.pack beside
                              the pack) become o2n_shbuild.py's -j,
                              --mem-gib, --best-of-two and --fix-pack;
                              unset: its defaults
  job-watch <folder>          follow that build until it ends
  job-status <folder>         its state; job-stop <folder> stops it
  fg-state                    frame generation's network, opt-in: with
                              O2N_FG_DLL naming the player's own
                              Lossless.dll (Lossless Scaling's), whether
                              limitlessnx-network.pack is made from it
                              (state: off, no_dll, missing, stale, ready)
  fg-pack [--forget]          make that pack on this computer
                              (third_party/limitlessnx/tools/
                              lsfg_convert.py) in <work>/framegen/ unless
                              it is ready; --forget deletes it

Every push also copies the settings app (build/Ounce2NX.nro) when it is
built and the card's differs: it shows only the rows its own code knows.
The default is packed off (runtime only).
A packed game (local.ini packed on) has one part, the title,
which carries the rest: its pushes send only the title (game, changed and
nsp; the others
copy nothing), not the settings app (the title installs its own), and a
title of 4 GiB or more is refused (FAT32 cannot hold it: state's copy
part says "pc" until it is installed from this computer: install). A
title installed with install counts as copied while it is the same file
and as changed after (state's copy part "installed": usb or lan), also
at 4 GiB or more, and
a card read never takes it off the record for not being in install/;
removing the card's title part keeps it (only all, the uninstall, takes
it off). A push of a game that is
not packed takes the card's packed.ini off it (the settings apps would
take the game's files for being in its title), and dlc-off.ini, the
packed title's DLC turned off on the console.
For a game whose profile offers frame generation and whose title holds the
runtime only, with O2N_FG_DLL set, it also copies frame generation's network
pack, made first when it is missing or stale (a pack that cannot be made is
left out, with a warning; the copy goes on). A title with the game's files
gets it in build-nsp, the same way. Without O2N_FG_DLL nothing of
Lossless.dll is read, made or copied.
What push copied is recorded per part in games/<folder>/copied.json
(git-ignored, like local.ini): the title, the game's code, its game.ini,
the shader pack (with its fix pack and storage table), the movie pack, the
game data (romfs) and the DLC that are on. state's "copy" compares that
record with the files now: copied, changed (since the copy), never
(copied), missing (nothing to copy yet). It knows only copies made through
the engine, and what the last card read found: the version the console
starts, for a profile of several ("card_version"; null when not known), and
the parked versions and DLC on the card, which state's remove offers one by
one ("card_items"). While the version the console starts is not the one
chosen here, the code and game.ini count as changed: the next copy switches
the console back. A DLC removed on the console comes off the record: while
it is on here, the next copy sends it again.

DLC (add-on content): state's "dlc" lists the DLC found where local.ini's
dlc points (unset: dlc/ in the game's dump folder), each with its kind:
content (copied when on), unlock (it only unlocks content inside the game:
copied when on, like content) or refused (another game's, or no game dump
to tell). The shader pack reads the RomFS of every DLC with content too, on
or off, so a DLC turned on at the console needs no new pack; a movie check
counts the movies of the DLC with content that are on, which the movie pack
does not cover. A DLC that only unlocks is read by neither.

--repo DIR reads games/ and build/ of another checkout (tests); the scripts
are always this checkout's. --via is sdftp's: ftp (default, or O2N_VIA),
usb, or the folder of a mounted card ("folder" while none is chosen: nothing
is copied then). The console's address and the keyset come from the
environment, as for the scripts (O2N_FTP_HOST, O2N_KEYS, ...).

Every line is an object with "t", its type:
  hello     {"protocol": "1.0", "engine", "repo", "commit", "version",
             "platform"}: always the first line. A front end refuses a
             protocol whose major number it does not know.
  log       {"level": "info" | "warn", "text"}: what the scripts print
  progress  {"task", "done", "total", "unit", "text"}: a long step; a
            shader translation or compile, the movie re-encode and an
            install add "eta" (seconds) and "left" ("about 1 h 35 min
            left") once the tool can judge it
  result    {"data": {...}}: the command's answer
  error     {"code", "text", "fix"}: why the command failed
  end       {"ok": true | false}: always the last line
Log and error texts have IP addresses, console serials and title IDs
replaced (<ip>, <serial>, <tid>), so a pasted log carries none of them.
"""
import contextlib
import hashlib
import importlib.util
import io
import json
import os
import re
import shutil
import signal
import stat
import struct
import subprocess
import sys
import tempfile
import threading
import time

PROTOCOL = "1.29"
HERE = os.path.dirname(os.path.abspath(__file__))
OWN_REPO = os.path.dirname(os.path.dirname(HERE))
SCRIPTS = os.path.join(OWN_REPO, "scripts")
REPO = OWN_REPO

# UTF-8 lines whatever the system's code page (Windows pipes default to it).
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except (AttributeError, ValueError):
    pass
_OUT = sys.stdout


_EMIT = threading.Lock()  # one line at a time: an install serves from threads


def emit(kind, **fields):
    fields = dict({"t": kind}, **fields)
    line = json.dumps(fields, ensure_ascii=False) + "\n"
    with _EMIT:
        _OUT.write(line)
        _OUT.flush()


REDACT = [
    (re.compile(r"\b\d{1,3}(?:\.\d{1,3}){3}\b"), "<ip>"),
    (re.compile(r"\bXA[A-Z]\d{8,}\b"), "<serial>"),
    (re.compile(r"\b(?:0x)?0100[0-9A-Fa-f]{12}\b"), "<tid>"),
    # A DLC's folder is named by its ID (the dump's and the card's dlc/).
    (re.compile(r"([/\\]dlc[/\\])[0-9A-Fa-f]{16}\b"), r"\1<tid>"),
    # The IDs of the DLC turned off (local.ini dlc_off, set-local).
    (re.compile(r"\bdlc_off\b.*"),
     lambda m: re.sub(r"\b[0-9A-Fa-f]{16}\b", "<tid>", m.group(0))),
]


def redact(text):
    for pat, rep in REDACT:
        text = pat.sub(rep, text)
    return text


class Failure(Exception):
    """A typed failure: the command ends with an error line."""

    def __init__(self, code, text, fix=""):
        super().__init__(text)
        self.code, self.text, self.fix = code, text, fix


class LogSink(io.TextIOBase):
    """A text stream whose lines become log lines."""

    def __init__(self, level):
        self.level, self.buf = level, ""

    def writable(self):
        return True

    def write(self, s):
        self.buf += s
        while "\n" in self.buf:
            line, self.buf = self.buf.split("\n", 1)
            if line.strip():
                emit("log", level=self.level, text=redact(line.rstrip()))
        return len(s)

    def flush(self):
        if self.buf.strip():
            emit("log", level=self.level, text=redact(self.buf.rstrip()))
        self.buf = ""


@contextlib.contextmanager
def scripts_output():
    """What the scripts print becomes log lines; their die() (SystemExit
    after a message on stderr) becomes a Failure with that message."""
    out, err = LogSink("info"), LogSink("warn")
    last = []

    class ErrSink(LogSink):
        def write(self, s):
            last.append(s)
            return super().write(s)

    err = ErrSink("warn")
    try:
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            yield
    except SystemExit as e:
        out.flush()
        err.flush()
        if e.code in (0, None):
            return
        msg = "".join(last).strip().splitlines()
        text = msg[-1] if msg else "the step stopped (exit %s)" % e.code
        text = re.sub(r"^[a-z\-]+: ", "", text)
        raise Failure("step_failed", redact(text))
    finally:
        out.flush()
        err.flush()


@contextlib.contextmanager
def stop_cleans_up():
    """The front end's Stop (SIGTERM to the process group) as a
    KeyboardInterrupt, so that a step removes what it keeps while it runs. For
    a step whose threads end soon: it waits for them. Windows ends the
    processes at once."""
    was = signal.signal(signal.SIGTERM, signal.default_int_handler)
    try:
        yield
    finally:
        signal.signal(signal.SIGTERM, was)


_MODULES = {}


def script(name, file):
    """A script of scripts/ as a module (file names may hold dashes)."""
    if name not in _MODULES:
        if SCRIPTS not in sys.path:
            sys.path.insert(0, SCRIPTS)
        spec = importlib.util.spec_from_file_location(name, os.path.join(SCRIPTS, file))
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        _MODULES[name] = mod
    return _MODULES[name]


def profile_mod():
    return script("o2n_profile", "o2n_profile.py")


def shbuild_mod():
    """tools/shaders/o2n_shbuild.py of the checkout the builds run from, as a
    module: which uam built a pack and what a newer one changes."""
    if "o2n_shbuild" not in _MODULES:
        spec = importlib.util.spec_from_file_location(
            "o2n_shbuild", os.path.join(REPO, "tools", "shaders", "o2n_shbuild.py"))
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        _MODULES["o2n_shbuild"] = mod
    return _MODULES["o2n_shbuild"]


# --- this checkout ------------------------------------------------------

SOURCE_FILE = ".o2n-source.json"  # written by o2n_fetch.py into a downloaded checkout


def checkout_source(path):
    """Where a downloaded checkout came from ({owner, repo, ref, commit}), or None."""
    try:
        with open(os.path.join(path, SOURCE_FILE)) as f:
            src = json.load(f)
    except (OSError, ValueError):
        return None
    return src if isinstance(src, dict) else None


def git_commit(path):
    git = shutil.which("git")
    if not git or not os.path.isdir(os.path.join(path, ".git")):
        src = checkout_source(path)
        return (src.get("commit") or "")[:12] or None if src else None
    try:
        r = subprocess.run([git, "-C", path, "rev-parse", "--short=12", "HEAD"],
                           capture_output=True, text=True, timeout=10)
    except (OSError, subprocess.SubprocessError):
        return None
    return r.stdout.strip() or None


def runtime_version():
    try:
        text = open(os.path.join(REPO, "include", "o2n", "version.h")).read()
    except OSError:
        return None
    m = re.search(r'O2N_VERSION\s+"([^"]+)"', text)
    return m.group(1) if m else None


EXE = ".exe" if os.name == "nt" else ""


def sync_disk():
    """Writes what the system still holds of written files to the disk.
    Windows has no os.sync; it keeps them when the app closes."""
    if hasattr(os, "sync"):
        os.sync()


def replace_file(src, dst):
    """os.replace. On Windows a file another program has open cannot be
    replaced (several engines run at once and read each other's files): try
    again for up to a second."""
    for attempt in range(50):
        try:
            os.replace(src, dst)
            return
        except PermissionError:
            if os.name != "nt" or attempt == 49:
                raise
            time.sleep(0.02)


def uam_bin():
    """This checkout's uam (scripts/build-shader-tools.sh, or a prebuilt
    toolkit)."""
    return os.path.join(REPO, "external", "bin", "o2n-uam" + EXE)


def platform_name():
    if sys.platform.startswith("linux"):
        return "linux"
    if sys.platform in ("win32", "cygwin"):
        return "windows"
    if sys.platform == "darwin":
        return "macos"
    return sys.platform


# --- doctor -------------------------------------------------------------

# The .NET the translator is built for (o2n_xlate.csproj's TargetFramework).
# .NET starts a program on that major version only: a newer one alone is not
# enough.
XLATE_DOTNET = 10
# --via while a card reader is the way and no folder is chosen yet.
NO_FOLDER = "folder"


def which_any(*names):
    for n in names:
        p = shutil.which(n)
        if p:
            return p
    return None


def devkitpro_dir():
    d = os.environ.get("DEVKITPRO") or ("/opt/devkitpro" if os.name != "nt" else "C:\\devkitPro")
    return d if os.path.isdir(d) else None


def own_tool(name):
    """external/bin's program (a toolkit's, or built there), or None."""
    for c in (name, name + ".exe"):
        own = os.path.join(REPO, "external", "bin", c)
        if os.path.isfile(own):
            return own
    return None


def dkp_tool(name):
    p = own_tool(name) or shutil.which(name)
    if p:
        return p
    d = devkitpro_dir()
    if d:
        for c in (name, name + ".exe"):
            q = os.path.join(d, "tools", "bin", c)
            if os.path.isfile(q):
                return q
    return None


def keys_path():
    """The keyset: O2N_KEYS as typed (o2n_profile.user_path), else
    ~/.switch/prod.keys."""
    return profile_mod().user_path(os.environ.get("O2N_KEYS", "")) or \
        os.path.expanduser(os.path.join("~", ".switch", "prod.keys"))


def keys_names(path):
    """The key names in a keyset (never the values)."""
    names = set()
    with open(path, errors="replace") as f:
        for line in f:
            if "=" in line:
                names.add(line.split("=", 1)[0].strip().lower())
    return names


# A shader pack build compiles as many shaders at once as the free memory
# holds, the largest in about 1 GB each, and leaves 2 GB or half of it free:
# on a computer with less memory than this it takes clearly longer.
LOW_MEMORY = 6 << 30


def total_memory():
    """Bytes of RAM, or None."""
    try:
        if sys.platform.startswith("linux"):
            with open("/proc/meminfo") as f:
                for line in f:
                    if line.startswith("MemTotal:"):
                        return int(line.split()[1]) * 1024
        elif os.name == "nt":
            import ctypes

            class MS(ctypes.Structure):
                _fields_ = [("len", ctypes.c_ulong), ("load", ctypes.c_ulong),
                            ("total", ctypes.c_ulonglong), ("avail", ctypes.c_ulonglong),
                            ("tp", ctypes.c_ulonglong), ("ap", ctypes.c_ulonglong),
                            ("tv", ctypes.c_ulonglong), ("av", ctypes.c_ulonglong),
                            ("ae", ctypes.c_ulonglong)]
            m = MS()
            m.len = ctypes.sizeof(MS)
            if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m)):
                return m.total
        elif sys.platform == "darwin":
            r = subprocess.run(["/usr/sbin/sysctl", "-n", "hw.memsize"], capture_output=True,
                               text=True)
            return int(r.stdout.strip())
    except (OSError, ValueError, AttributeError):
        pass
    return None


# How to get each tool, by system. Short and concrete: a command or a page.
FIX = {
    "python": {
        "any": "Install Python 3.10 or newer",
    },
    "keys": {
        "any": "Dump them from your console with Lockpick_RCM, then choose prod.keys",
    },
    "devkitpro": {
        "linux": "Install switch-dev, deko3d and uam (devkitpro.org)",
        "windows": "Install devkitPro with Switch development (devkitpro.org)",
        "macos": "Install switch-dev, deko3d and uam (devkitpro.org)",
    },
    "build_tool": {
        "any": "Install it with your package manager",
    },
    "runtime": {
        "any": "Included in releases. Building it needs devkitPro, CMake and Ninja",
    },
    "settings_app": {
        "any": "Included in releases. Building it needs devkitPro, CMake and Ninja",
    },
    "fg_dll": {
        "any": "Choose your own Lossless.dll, from Lossless Scaling's folder",
    },
    "fg_convert": {
        "any": "Details are on the Activity page",
    },
    "hacbrewpack": {
        "linux": "Included in releases, or run scripts/build-hacbrewpack.sh",
        "macos": "Included in releases, or run scripts/build-hacbrewpack.sh",
        "any": "Included in releases, or set O2N_HACBREWPACK to your own",
    },
    "switch_tools": {
        "any": "Included in releases, or install devkitPro's switch-tools",
    },
    "shader_tools": {
        "any": "Included in releases, or run 'make shader-tools'",
    },
    "dotnet": {
        "linux": "Install .NET %d with your package manager" % XLATE_DOTNET,
        "any": "Get .NET %d from dot.net" % XLATE_DOTNET,
    },
    "shader_python": {
        "any": "Reads the shaders of the game files",
    },
    "work": {
        "any": "A large game needs about 25 GB",
    },
    "output": {
        "any": "Choose a folder outside the source folder",
    },
    "memory": {
        "any": "Shader packs take longer",
    },
    "ffmpeg": {
        "linux": "For movies. Install ffmpeg with libvpx",
        "windows": "For movies. Get ffmpeg from ffmpeg.org and add it to the PATH",
        "macos": "For movies. Run 'brew install ffmpeg'",
    },
    "astc": {
        "any": "Included in releases, or run scripts/build-astc.sh",
    },
    "usb": {
        "linux": "Install glib2 and gvfs-mtp",
        "macos": "Included in releases, or run scripts/build-libusb.sh",
        "windows": "Part of Windows. N editions need the Media Feature Pack",
        "any": "Not on this system. Use FTP or a card reader",
    },
    "console": {
        "any": "Start an FTP app on the console and enter the address it shows",
    },
    # A card that cannot be reached over the other ways.
    "console_usb": {
        "any": "On the console, open Ounce2NX, System, Transfer files, and connect the cable",
    },
    "console_folder": {
        "any": "Choose the SD card in a card reader",
    },
}


def usb_library():
    """What copies over USB go through: gio on Linux, libusb on macOS (as
    scripts/o2n_nspinstall.py finds it), Windows' own MTP. None: not
    there."""
    if platform_name() == "linux":
        return which_any("gio")
    if platform_name() == "macos":
        for name in script("o2n_nspinstall", "o2n_nspinstall.py").libusb_names():
            if os.path.isfile(name):
                return name
    if platform_name() == "windows":
        name = os.path.join(os.environ.get("SystemRoot", "C:\\Windows"), "System32",
                            "PortableDeviceApi.dll")
        return name if os.path.isfile(name) else None
    return None


def fix_for(key):
    f = FIX.get(key, {})
    return f.get(platform_name()) or f.get("any", "")


def check(cid, title, needed_for, ok, detail, fix_key=None, warn=False, optional=False,
          path=""):
    """A line of the doctor. detail: what is wrong, when more than that it is
    not there, or where it is; fix: how to get it; path: the file or folder
    in use, chosen or not."""
    if ok:
        status = "ok"
    elif warn:
        status = "warn"
    elif optional:
        status = "optional"
    else:
        status = "missing"
    return {"id": cid, "title": title, "for": needed_for, "status": status,
            "detail": detail, "fix": "" if ok else fix_for(fix_key or cid), "path": path}


SHADER_PYTHON_PROBE = """import lz4.block
try:
    from compression import zstd
except ImportError:
    from backports import zstd
"""


def keys_check():
    """(whether the keyset has what a title needs, its path or what is wrong
    with it, its path)."""
    kp = keys_path()
    if not os.path.isfile(kp):
        # A keyset chosen and gone is named; none yet needs no words.
        return False, "%s not found" % kp if os.environ.get("O2N_KEYS") else "", kp
    try:
        names = keys_names(kp)
    except OSError as e:
        return False, "%s cannot be read (%s)" % (kp, e), kp
    ok = "header_key" in names and any(n.startswith("key_area_key_application_") for n in names)
    return ok, kp if ok else "%s has no header_key or application key area keys" % kp, kp


def doctor_checks():
    out = []
    v = sys.version_info
    out.append(check("python", "Python", ["all"], v >= (3, 10),
                     "%d.%d.%d" % (v.major, v.minor, v.micro)))

    ok, detail, kp = keys_check()
    out.append(check("keys", "Console keys", ["nsp"], ok, detail, path=kp))

    nso = os.path.join(REPO, "build", "o2n-game.nso")
    out.append(check("runtime", "Runtime", ["nsp"], os.path.isfile(nso),
                     nso if os.path.isfile(nso) else "not built"))
    nro = os.path.join(REPO, "build", "Ounce2NX.nro")
    out.append(check("settings_app", "Settings app", ["push"], os.path.isfile(nro),
                     nro if os.path.isfile(nro) else "not built"))

    hac = os.environ.get("O2N_HACBREWPACK") or os.path.join(REPO, "external", "bin",
                                                            "hacbrewpack")
    if not os.path.isfile(hac) and os.path.isfile(hac + ".exe"):
        hac += ".exe"
    if not os.path.isfile(hac):
        hac = which_any("hacbrewpack") or ""
    hac = os.path.abspath(hac) if hac else ""  # .env names it from the checkout
    out.append(check("hacbrewpack", "hacBrewPack", ["nsp"], bool(hac),
                     hac))
    tools = [(n, dkp_tool(n)) for n in ("npdmtool", "nacptool")]
    missing = [n for n, p in tools if not p]
    out.append(check("switch_tools", "Switch tools", ["nsp"], not missing,
                     "found" if not missing else "missing: " + ", ".join(missing)))

    dkp = devkitpro_dir()
    gcc = None
    if dkp:
        for c in ("aarch64-none-elf-gcc", "aarch64-none-elf-gcc.exe"):
            q = os.path.join(dkp, "devkitA64", "bin", c)
            if os.path.isfile(q):
                gcc = q
    out.append(check("devkitpro", "devkitPro", ["source"], bool(gcc),
                     gcc or ("no devkitA64 in %s" % dkp if dkp else ""),
                     optional=True))
    for tool, title in (("make", "Make"), ("cmake", "CMake"), ("ninja", "Ninja")):
        p = which_any(tool)
        out.append(check(tool, title, ["source"], bool(p), p or "",
                         fix_key="build_tool", optional=True))

    uam = uam_bin()
    xlate = os.path.join(REPO, "external", "xlate", "o2n_xlate.dll")
    has_uam, has_xlate = os.path.isfile(uam), os.path.isfile(xlate)
    # The one that is missing is named: a found compiler alone reads as done.
    out.append(check("shader_tools", "Shader tools", ["shaders"],
                     has_xlate and has_uam,
                     "found" if has_xlate and has_uam
                     else "the translator is missing" if has_uam
                     else "the compiler is missing" if has_xlate
                     else ""))
    dotnet = which_any("dotnet")
    vers = []
    if translator_has_runtime():
        dotnet = None  # the translator brings its own
    if dotnet:
        try:
            r = subprocess.run([dotnet, "--list-runtimes"], capture_output=True, text=True,
                               errors="replace", timeout=20)
            vers = sorted({int(v) for v in
                           re.findall(r"Microsoft\.NETCore\.App (\d+)\.", r.stdout)})
        except (OSError, subprocess.SubprocessError):
            pass
    # Only a translator built without its own .NET (make shader-tools) needs
    # the system's; the prebuilt one carries it (the row is ready, bundled).
    if translator_has_runtime():
        detail = "bundled"
    elif XLATE_DOTNET in vers:
        detail = "version %d" % XLATE_DOTNET
    elif vers:
        detail = "found version %s, not %d" % (", ".join(map(str, vers)), XLATE_DOTNET)
    else:
        detail = dotnet or ""
    out.append(check("dotnet", ".NET %d runtime" % XLATE_DOTNET, ["shaders"],
                     translator_has_runtime() or XLATE_DOTNET in vers, detail))
    py = shader_python()
    py_ok, py_detail = os.path.isfile(py), py
    if not py_ok:
        py_detail = ""
    else:
        # What the extractor imports (o2n_shextract.py): lz4, and zstd.
        try:
            r = subprocess.run([py, "-I", "-c", SHADER_PYTHON_PROBE], capture_output=True,
                               text=True, errors="replace", timeout=60)
            if r.returncode != 0:
                py_ok = False
                last = (r.stderr.strip().splitlines() or ["no output"])[-1]
                py_detail = "%s lacks its packages (%s)" % (py, last)
        except (OSError, subprocess.TimeoutExpired) as e:
            py_ok, py_detail = False, "%s does not start (%s)" % (py, e)
    out.append(check("shader_python", "Shader extractor", ["shaders"], py_ok,
                     py_detail))
    mem = total_memory()
    out.append(check("memory", "Memory", ["shaders"], bool(mem) and mem >= LOW_MEMORY,
                     ("%.0f GB" % (mem / (1 << 30))) if mem else "unknown",
                     warn=bool(mem)))
    wfree = free_bytes(work_root())
    out.append(check("work", "Space for shader builds", ["shaders"],
                     wfree is not None and wfree >= WORK_FREE,
                     ("%.0f GB free" % (wfree / (1 << 30))) if wfree is not None
                     else "cannot read %s" % work_root(), warn=wfree is not None,
                     path=work_root()))
    out_root = profile_mod().output_root()
    titles = profile_mod().titles_root()
    why = titles_problem()
    folder = profile_mod().titles_dir(REPO)
    out.append(check("titles", "Titles folder", ["nsp"], not why, why or folder, path=folder))
    why = output_problem()
    folder = os.path.join(out_root, "packs") if out_root else work_root()
    out.append(check("output", "Shader pack folder", ["shaders"] if titles else ["nsp", "shaders"],
                     not why, why or folder, path=out_root or work_root()))
    ffmpeg, _, ffmpeg_why = ffmpeg_check()
    out.append(check("ffmpeg", "ffmpeg (VP9)", ["movies"], not ffmpeg_why,
                     ffmpeg_why or ffmpeg, optional=True))
    astc, astc_why = astc_check()
    out.append(check("astc", "Picture converter", ["movies"], not astc_why, astc_why or astc,
                     optional=True))
    usb = usb_library()
    out.append(check("usb", "USB copies", ["usb"], bool(usb),
                     usb or "", optional=True))
    via = (os.environ.get("O2N_VIA") or "ftp").strip()
    if via == "ftp":
        host = os.environ.get("O2N_FTP_HOST") or os.environ.get("O2N_DEVICE_IP")
        out.append(check("console", "Console address", ["push"], bool(host),
                         ("set in the checkout's .env" if "O2N_FTP_HOST" in FROM_ENV_FILE else
                          "set") if host else "not set"))
    elif via == NO_FOLDER:
        out.append(check("console", "SD card folder", ["push"], False, "",
                         fix_key="console_folder"))
    else:
        out.append(check("console", "Console address", ["push"], True,
                         "not needed: copies go over USB" if via in ("usb", "mtp") else
                         "not needed: copies go to a card folder"))
    return out


# --- games --------------------------------------------------------------

def games_dir():
    return os.path.join(REPO, "games")


def profile_dir(folder):
    if not re.fullmatch(r"[A-Za-z0-9._\-]+", folder or "") or folder.startswith("."):
        raise Failure("bad_folder", "%r is not a game folder name" % folder)
    d = os.path.join(games_dir(), folder)
    if not os.path.isfile(os.path.join(d, "profile.ini")):
        raise Failure("no_profile", "games/%s has no profile.ini" % folder,
                      "Pick a game from the list")
    return d


def read_keys(d):
    """The profile's keys as one dict (later lines win), and its patch lines."""
    keys, patches = {}, []
    try:
        for _at, line in profile_mod().lines(d):
            k, v = line.split("=", 1)
            k, v = k.strip(), v.split(" #", 1)[0].strip()  # as the scripts read it
            keys[k] = v
            if k in ("patch", "code", "present_gate", "frame_steps"):
                patches.append(v)
    except profile_mod().ProfileError as e:
        raise Failure("bad_profile", redact(str(e)))
    return keys, patches


def game_info(folder):
    d = profile_dir(folder)
    adopt_copied(folder)
    keys, patches = read_keys(d)
    local = {k: keys.get(k, "") for k in profile_mod().LOCAL_KEYS}
    try:
        version = int(keys.get("version", "0"), 0)
    except ValueError:
        version = None
    several = profile_mod().versions(d)
    vdir = profile_mod().version_dir(d) if several else None
    try:
        names = profile_mod().game_versions(d)
    except profile_mod().ProfileError:
        names = {}
    return {
        "folder": folder,
        "name": keys.get("name", folder),
        "version": version,
        # The game's own name of each version (game_version, such as
        # 1.1.1), by version number as text; a version without one is left
        # out (a front end shows the number).
        "version_names": {str(v): n for v, n in names.items()},
        # A profile still being made: front ends list it only when asked.
        "experimental": keys.get("experimental", "").split(" #", 1)[0].strip().lower() in
        ("1", "yes", "true", "on"),
        # The game needs the console overclocked to play well
        # (overclocking = required): front ends list it apart.
        "overclocking": keys.get("overclocking", "").split(" #", 1)[0].strip() == "required",
        # The profile offers frame generation: its network is a step of this
        # game (fg_step).
        "frame_generation": keys.get("frame_generation", "").split(" #", 1)[0].strip() in
        ("off", "quality", "performance"),
        "local": local,
        # The title carries the game's files (local.ini packed; unset: off).
        "packed": profile_mod().packed(local),
        # The module dump NSP does (module_dump_packed; unset: as the title).
        "module_dump_packed": profile_mod().module_dump_packed(local),
        "has_local": os.path.isfile(os.path.join(d, profile_mod().LOCAL_NAME)),
        # What the chosen movie pack was made with, when the app made it.
        "movie_pack_made": movie_pack_made(os.path.expanduser(local["movie_pack"]))
        if local["movie_pack"] else None,
        # What its smaller menu pictures are made of (picture_files), or None.
        "pictures": profile_mod().pictures(d),
        # A game whose patches name a module it loads at run time (nro0+...)
        # needs those modules next to its dump before its shaders can be
        # extracted.
        "loads_modules": any(re.search(r"\bnro\d+\+", p) for p in patches),
        "custom_shaders": os.path.isdir(os.path.join(d, "custom_shaders")) or bool(
            vdir and os.path.isdir(os.path.join(vdir, "custom_shaders"))),
        # The versions the profile is made for: versions/<version>/ of a
        # profile of several, else its one version (none when unreadable).
        "versions": several or ([version] if version is not None else []),
        "several_versions": bool(several),
        # The dump folder the chosen exefs is in ("" for an exefs elsewhere).
        "dump_root": dump_root(local["exefs"]),
    }


def cmd_games(_args):
    out = []
    d = games_dir()
    for name in sorted(os.listdir(d)) if os.path.isdir(d) else []:
        if os.path.isfile(os.path.join(d, name, "profile.ini")):
            try:
                out.append(game_info(name))
            except Failure as e:
                out.append({"folder": name, "error": e.text})
    return {"games": out}


def nsp_path(info):
    return profile_mod().nsp_path(REPO, info["name"], info["folder"])


def update_path(info):
    return profile_mod().update_path(REPO, info["name"], info["folder"])


def module_dump_path(info):
    """The module dump NSP: the title for the first run of a game that loads
    modules (o2n_profile.module_dump_path)."""
    return profile_mod().module_dump_path(REPO, info["name"], info["folder"])


def name_problem(path):
    """Why local.ini cannot hold path, or None: " #" starts a comment there,
    and it is UTF-8."""
    if " #" in path:
        return "Names with \" #\" do not work: %s" % path
    try:
        path.encode("utf-8")
    except UnicodeEncodeError:
        return "Names that are not UTF-8 do not work: %s" % path
    return None


def folder_problem(out, what):
    """Why the chosen folder out cannot hold `what` (titles, shader packs),
    or None. They are private: inside the checkout only in private/, which
    git ignores and make clean keeps (build/ is removed by make clean)."""
    if not out:
        return None
    try:
        rel = os.path.relpath(out, REPO)
    except ValueError:  # another drive (Windows): outside the checkout
        return None
    if rel == "." or not (rel == ".." or rel.startswith(".." + os.sep)):
        if rel.split(os.sep)[0] != "private":
            return ("%s is inside the source folder, git would see the %s. Choose a folder "
                    "outside it" %
                    (out, what))
    return None


def output_problem():
    """Why the chosen output folder cannot hold what goes there, or None."""
    pm = profile_mod()
    return name_problem(pm.output_root() or work_root()) or folder_problem(
        pm.output_root(), "shader packs" if pm.titles_root() else "titles and shader packs")


def titles_problem():
    """Why the chosen titles folder cannot hold titles, or None."""
    return folder_problem(profile_mod().titles_root(), "titles")


def check_output():
    why = output_problem()
    if why:
        raise Failure("bad_output", why, "Choose another shader pack folder in Settings")


def check_titles():
    """The folder the title goes to: its own, else the output folder."""
    if profile_mod().titles_root():
        why = titles_problem()
        if why:
            raise Failure("bad_output", why, "Choose another titles folder in Settings")
    else:
        check_output()


def dump_check(info):
    """(ok, detail) for the game's dump."""
    exefs = os.path.expanduser(info["local"].get("exefs") or "")
    if not exefs:
        return False, "Choose the folder of your dump, with base and updates in it"
    return exefs_check(info, exefs)


def made_for(info):
    """The versions the profile is made for, for messages."""
    return " or ".join(version_name(v, info) for v in info["versions"]) or "another version"


def exefs_check(info, exefs, version=None):
    """(ok, detail) for `exefs` as the game's dump (as `version`, for a
    profile of several versions). info None: a game without a profile yet
    (new-game), only the checks of the files themselves."""
    if os.path.isfile(exefs):
        try:
            with open(exefs, "rb") as f:
                nup = f.read(3) == b"NUP"
        except OSError:
            nup = False
        return False, ("%s is a NUP file, extract it first" % exefs if nup else
                       "%s is a file, choose your dump's folder" % exefs)
    if not os.path.isdir(exefs):
        return False, ("%s not found. Connect its drive, then refresh" % exefs)
    if not os.path.isfile(os.path.join(exefs, "main.npdm")):
        return False, "%s has no main.npdm" % exefs
    romfs = os.path.join(os.path.dirname(exefs.rstrip("/\\")), "romfs")
    if not os.path.isdir(romfs):
        return False, "No romfs folder next to %s" % exefs
    # A copy that did not finish: its module IDs (in the header) still pass,
    # and the shader step fails much later.
    try:
        names = sorted(os.listdir(exefs))
    except OSError:
        names = []
    for name in names:
        short = profile_mod().nso_cut_short(os.path.join(exefs, name))
        if short:
            return False, ("%s in %s is cut short (%d of %d bytes). Copy the dump again" %
                           (name, exefs, short[0], short[1]))
    if info is None:
        return True, exefs
    m = re.search(r"[/\\]updates[/\\](\d+)[/\\]exefs[/\\]?$", exefs)
    if m and info["versions"] and int(m.group(1)) not in info["versions"]:
        return False, ("This dump is update %s, but %s is needed" %
                       (m.group(1), made_for(info)))
    if version is None and info["several_versions"]:
        # Which of the profile's versions this dump is. None: it is another
        # build than each of them, or its code cannot be read (then it
        # passes, as a dump of one version's would).
        pm = profile_mod()
        d = profile_dir(info["folder"])
        version = pm.matching_version(d, exefs)
        if version is None:
            try:
                bad = all(pm.dump_mismatch(d, exefs, v) for v in info["versions"])
            except pm.ProfileError as e:
                return False, str(e)
            if bad:
                return False, "This dump is not %s" % (
                    made_for(info))
            return True, exefs
    wrong = dump_wrong(info, exefs, version)
    if wrong:
        return False, wrong
    return True, exefs


def dump_wrong(info, exefs=None, version=None):
    """What is said when the chosen dump (or `exefs`) is another update than
    the one the profile is made for (its module_id lines; those of
    `version` for a profile of several versions), else None."""
    if exefs is None:
        exefs = os.path.expanduser(info["local"].get("exefs") or "")
    if not exefs or not os.path.isdir(exefs):
        return None
    pm = profile_mod()
    try:
        bad = pm.dump_mismatch(profile_dir(info["folder"]), exefs, version)
    except pm.ProfileError as e:
        return str(e)
    return pm.wrong_update(info["version"] if version is None else version) if bad else None


def version_of_code(info, module, nros):
    """The version the profile is made for that a game's code is, or None
    (o2n_profile.version_of_code)."""
    pm = profile_mod()
    try:
        return pm.version_of_code(profile_dir(info["folder"]), info["versions"], module, nros)
    except pm.ProfileError as e:
        raise Failure("bad_profile", str(e))


# --- the dump's folder ---------------------------------------------------
# A dump folder holds base/exefs (the game as sold) and updates/<version>/exefs,
# each with its romfs beside it. The game's dump is the exefs of the version
# the profile is made for.

def dump_root(exefs):
    """The dump folder an exefs is in (<root>/base/exefs or
    <root>/updates/<n>/exefs), or "" for an exefs in another place."""
    if not exefs:
        return ""
    e = os.path.abspath(os.path.expanduser(exefs)).rstrip("/\\")
    up = os.path.dirname(e)
    if os.path.basename(e) != "exefs":
        return ""
    if os.path.basename(up) == "base":
        return os.path.dirname(up)
    if os.path.basename(up).isdigit() and os.path.basename(os.path.dirname(up)) == "updates":
        return os.path.dirname(os.path.dirname(up))
    return ""


def version_name(v, info=None):
    """A version for messages: the game's own name of it when the profile
    has one (game_version), else the base game or the update's number."""
    num = "the base game" if v == 0 else "update %d" % v
    name = (info or {}).get("version_names", {}).get(str(v))
    if name:
        return "version %s (%s)" % (name, num)
    return num


def scan_dump(info, path):
    """(root, candidates, named) for a folder picked as the dump: its dump
    folder (the folder picked, or the one it is in when an exefs,
    updates/<n>, updates or base folder was picked), each version in it, as
    {"version", "exefs", "ok", "detail"}, and the version the folder picked
    names (base, updates/<n> or their exefs; else None). A hand-made exefs
    elsewhere is its own one candidate (version None)."""
    p = os.path.abspath(os.path.expanduser(path))
    if os.path.isfile(os.path.join(p, "main.npdm")) and not dump_root(p):
        ok, detail = exefs_check(info, p)
        return p, [{"version": None, "exefs": p, "ok": ok, "detail": detail}], None
    root = dump_root(p)
    named = profile_mod().dump_version(p) if root else None
    if not root:
        name, up = os.path.basename(p), os.path.dirname(p)
        if name.isdigit() and os.path.basename(up) == "updates":
            root, named = os.path.dirname(up), int(name)
        elif name in ("updates", "base"):
            root, named = up, (0 if name == "base" else None)
        else:
            root = p
    # A hand-made folder holding exefs and romfs itself is one dump.
    own = os.path.join(root, "exefs")
    if os.path.isfile(os.path.join(own, "main.npdm")) and \
            os.path.isdir(os.path.join(root, "romfs")):
        ok, detail = exefs_check(info, own)
        return root, [{"version": None, "exefs": own, "ok": ok, "detail": detail}], None
    places = [(0, os.path.join(root, "base"))]
    upd = os.path.join(root, "updates")
    try:
        places += sorted((int(n), os.path.join(upd, n)) for n in os.listdir(upd) if n.isdigit())
    except OSError:
        pass
    out = []
    sup = info["versions"] if info else []
    for v, d in places:
        exefs = os.path.join(d, "exefs")
        # What looks like a dump: an exefs with main.npdm, its romfs beside
        # it. A version the profile is made for counts whenever its exefs is
        # there, so the checks say what it lacks.
        own = v in sup and os.path.isdir(exefs)
        if not own and not (os.path.isfile(os.path.join(exefs, "main.npdm")) and
                            os.path.isdir(os.path.join(d, "romfs"))):
            continue
        if not sup or v in sup:
            ok, detail = exefs_check(info, exefs,
                                     v if info and info["several_versions"] else None)
            out.append({"version": v, "exefs": exefs, "ok": ok, "detail": detail})
            continue
        if v == 0:
            # Some dumpers put a merged update in base/. Check its modules.
            ok, detail = exefs_check(info, exefs)
            if ok:
                out.append({"version": None, "exefs": exefs, "ok": True, "detail": detail})
                continue
        label = version_name(v, info)
        detail = "%s; the profile is made for %s." % (label[0].upper() + label[1:], made_for(info))
        out.append({"version": v, "exefs": exefs, "ok": False, "detail": detail})
    return root, out, named


def dump_choices(info):
    """The versions the profile is made for that the chosen dump's folder
    holds, [{"version", "exefs"}] (for a profile of several versions)."""
    root = dump_root(info["local"].get("exefs") or "")
    if not root or not info["several_versions"]:
        return []
    out = []
    for v in info["versions"]:
        d = os.path.join(root, "base") if v == 0 else os.path.join(root, "updates", str(v))
        if os.path.isfile(os.path.join(d, "exefs", "main.npdm")) and \
                os.path.isdir(os.path.join(d, "romfs")):
            out.append({"version": v, "exefs": os.path.join(d, "exefs")})
    return out


def cmd_dump_root(args):
    """Chooses the game's dump from its dump folder: the version the profile
    is made for, when it is there and passes the checks."""
    if len(args) != 2:
        raise Failure("usage", "usage: dump-root <folder> <dump folder>")
    info = game_info(args[0])
    path = os.path.expanduser(args[1])
    if os.path.isfile(path):
        ok, detail = exefs_check(info, path)  # says what the file is
        raise Failure("no_dump", detail)
    if not os.path.isdir(path):
        raise Failure("no_dump", "%s not found. Connect its drive, then try again" % path)
    root, cands, named = scan_dump(info, path)
    good = [c for c in cands if c["ok"]]
    pick = None
    if info["several_versions"] and named in info["versions"]:
        # A version's own folder picked: that version, or why not.
        c = next((c for c in cands if c["version"] == named), None)
        if c is None:
            d = os.path.join(root, "base") if named == 0 else \
                os.path.join(root, "updates", str(named))
            c = {"ok": False, "detail": exefs_check(info, os.path.join(d, "exefs"), named)[1]}
        if not c["ok"]:
            raise Failure("bad_dump", c["detail"])
        pick = c
    elif good and info["several_versions"]:
        # The version chosen now while this folder holds it and it passes
        # (the same folder picked again), else the newest; the dump step
        # offers the others (dump_choices).
        now = os.path.abspath(os.path.expanduser(info["local"].get("exefs") or ""))
        pick = next((c for c in good if os.path.abspath(c["exefs"]) == now), None) or \
            max(good, key=lambda c: -1 if c["version"] is None else c["version"])
    elif len(good) == 1:
        pick = good[0]
    if pick:
        cmd_set_local([args[0], "exefs=" + pick["exefs"]])
        return {"root": root, "exefs": pick["exefs"], "version": pick["version"],
                "candidates": cands}
    base = next((c for c in cands if c["version"] == 0 and 0 not in info["versions"]), None)
    if base and not good and not any(c["version"] in info["versions"] for c in cands):
        # A dump with an update in it, in the base game's folder.
        pm = profile_mod()
        v = version_of_code(
            info, lambda mod: pm.nso_module_id(os.path.join(base["exefs"], mod)),
            pm.nrr_hashes(os.path.join(os.path.dirname(base["exefs"]), "romfs")))
        if v is not None:
            raise Failure("bad_dump", "The base folder in %s is %s" % (root, version_name(v, info)),
                          "Move it to updates/%d, then choose the folder again" % v)
    found = [version_name(c["version"], info) for c in (good if len(good) > 1 else cands)
             if c["version"] is not None]  # (a hand-made exefs has none)
    found = ", ".join(found[:-1]) + " and " + found[-1] if len(found) > 1 else "".join(found)
    if len(good) > 1:
        # Only a profile whose version cannot be read lets several pass.
        raise Failure("several_versions", "%s holds %s, the profile does not say which one it "
                      "needs" % (root, found), "Set version in the game's profile.ini")
    if not cands:
        raise Failure("no_dump", "No dump in %s" % root,
                      "Choose the folder with base and updates in it")
    want = [c for c in cands if c["version"] in info["versions"] or c["version"] is None or
            not info["versions"]]
    if want:
        raise Failure("bad_dump", want[-1]["detail"])
    raise Failure("no_version", "%s holds %s, but %s is needed" % (
        root, found, made_for(info)),
        "Choose a dump of %s or extract its NUP" % made_for(info))


# --- a new game ----------------------------------------------------------


CREATE_NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)


NAME_MAX = 64


EXTRACT_FORMAT_1 = (
    "5f11bfe26809a86400c81adc720487f6b9fb6372",
    "3b46e9a8b8ce62abfbe302a8540d5338ff1a99dd",
    "233e99c241ac061eac5354fef5ac8d69174091a7acd587d4af9c326c3a84b287",
    "846ce5b36b62e31fb58e29b87f9e6e6342e11b191232d9d8cf96afcfd4b58bb2",
)


SHADER_ETA = re.compile(r", ~(?:(\d+)h )?(?:(\d+)m )?(\d+)s left$")


USER_PROFILE = "# Ounce2NX user-added profile"


GENERATED_PARTS = ("nsp", "pack", "work", "movies")


def cmd_new_game(args):
    """Makes a profile for a game that has none, games/<folder>/ (the folder
    made from its name), through pack-game.py new: its title ID, the version
    of its dump and local.ini with that dump. The dump: the newest version in
    the dump folder picked, or the version folder picked. A NUP file: the
    newest version it holds, with no dump chosen yet (the front end then
    extracts it with nup)."""
    if len(args) != 2:
        raise Failure("usage", "usage: new-game <dump folder or file.nup> <name>")
    path, name = os.path.expanduser(args[0]), " ".join(args[1].split())
    if not name:
        raise Failure("bad_value", "The game needs a name.")
    if len(name) > NAME_MAX:
        raise Failure("bad_value", "The name has %d characters; at most %d fit." %
                      (len(name), NAME_MAX))
    if os.path.isfile(path) and is_nup(path):
        version, exefs, tmp = new_game_nup(os.path.abspath(path))
        try:
            res = make_new_game(exefs, name, version=version)
            cmd_set_local([res["folder"], "exefs="])  # the extraction chooses it
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
        res.update(exefs="", version=version, nup=os.path.abspath(path))
        return res
    if os.path.isfile(path):
        raise Failure("no_dump", exefs_check(None, path)[1])
    if not os.path.isdir(path):
        raise Failure("no_dump", "%s is not there. If it is on another drive, connect it, "
                      "then try again." % path)
    root, cands, named = scan_dump(None, path)
    good = [c for c in cands if c["ok"]]
    if named is not None:
        pick = next((c for c in cands if c["version"] == named), None)
        if pick is None or not pick["ok"]:
            d = os.path.join(root, "base") if named == 0 else \
                os.path.join(root, "updates", str(named))
            raise Failure("bad_dump", pick["detail"] if pick else
                          exefs_check(None, os.path.join(d, "exefs"))[1])
    elif good:
        pick = max(good, key=lambda c: -1 if c["version"] is None else c["version"])
    elif cands:
        raise Failure("bad_dump", cands[-1]["detail"])
    else:
        raise Failure("no_dump", "%s holds no dump." % root,
                      "Choose the folder with base and updates in it.")
    res = make_new_game(pick["exefs"], name)
    res.update(exefs=pick["exefs"], version=pick["version"])
    return res


def refuse_wrong_dump(info):
    wrong = dump_wrong(info)
    if wrong:
        raise Failure("wrong_update", wrong, "Choose a dump of that update")


def refuse_old_pictures(info):
    if pictures_outdated(info):
        raise Failure("old_pictures", "An older version made the menu pictures",
                      "Run Movies and pictures first")


# --- Dump records -------------------------------------------------------
# The profile's dump lines (scripts/o2n_dumprec.py): the number of files,
# the bytes and one SHA-256 of each part of the dump the profile was made
# with, no file names. A title with the game's files and a copy of them
# check the parts they take against it first.

ANYWAY = "--anyway"  # build-nsp and push: go on with a dump that differs


def dumprec_mod():
    mod = script("o2n_dumprec", "o2n_dumprec.py")
    # One cache of the files' SHA-256s with the copies and the title build.
    mod.o2n_card.CACHE_DIR = work_root()
    return mod


def record_parts(info, kinds=("exefs", "romfs", "dlc")):
    """[(part, folder)] of the chosen dump that kinds name: its exefs, its
    romfs and the DLC that are on (one dumped without a version folder is
    its version 0); none while no dump is chosen."""
    if not info["local"].get("exefs"):
        return []
    exefs, romfs, _ = dump_paths(info)
    out = [(k, p) for k, p in (("exefs", exefs), ("romfs", romfs)) if k in kinds]
    if "dlc" in kinds:
        out += [("dlc/%s/%d" % (d["id"], d["version"] or 0), d["romfs"])
                for d in dlc_scan(info)[1] if d["on"]]
    return out


def read_records(info):
    """The profile's dump record of the chosen version: {part: record}."""
    dr = dumprec_mod()
    try:
        return dr.records(profile_dir(info["folder"]))
    except (dr.RecordError, dr.o2n_profile.ProfileError) as e:
        raise Failure("bad_record", str(e), "Fix or delete the profile's dump lines")


def record_ticker(text):
    """tick(done, total) for o2n_dumprec: progress lines, four a second."""
    last = [0.0]

    def tick(done, total):
        now = time.time()
        if now - last[0] >= 0.25 or done == total:
            last[0] = now
            emit("progress", task="dump", done=done, total=total, unit="bytes", text=text)
    return tick


def check_record(info, kinds, anyway=False):
    """Checks the chosen dump's parts of kinds against the profile's record
    before they are used: a part that differs stops (dump_differs) unless
    anyway. A dump with no record goes on, unchecked."""
    recs = read_records(info)
    if not recs:
        emit("log", level="info", text="No record of this dump, not checked")
        return
    dr = dumprec_mod()
    results = dr.check(record_parts(info, kinds), recs,
                       tick=record_ticker("Checking the dump against its record"))
    for r in results:
        emit("log", level="info", text=dr.text(r))
    bad = [dr.text(r) for r in results if r["status"] in ("differs", "missing")]
    if bad and not anyway:
        raise Failure("dump_differs", ". ".join(bad),
                      "Choose another dump or go on with this one")
    if bad:
        emit("log", level="warn", text="Going on with a dump that differs from its record.")


def record_state(info):
    """The dump step's record: {"parts": the parts recorded for the chosen
    version, "error": why the lines cannot be read}."""
    dr = dumprec_mod()
    try:
        return {"parts": len(dr.records(profile_dir(info["folder"]))), "error": ""}
    except (dr.RecordError, dr.o2n_profile.ProfileError) as e:
        return {"parts": 0, "error": str(e)}


def chosen_dump(info):
    """Stops unless the chosen dump is there and of the profile's update."""
    ok, why = dump_check(info)
    if not ok:
        raise Failure("no_dump", why, "Choose the game files first")
    refuse_wrong_dump(info)


def cmd_dump_check(args):
    """Reads every file of the chosen dump again and checks it against the
    profile's record."""
    if len(args) != 1:
        raise Failure("usage", "usage: dump-check <folder>")
    info = game_info(args[0])
    chosen_dump(info)
    recs = read_records(info)
    if not recs:
        raise Failure("no_record", "The profile has no record of this version",
                      "Record a dump you know is good")
    dr = dumprec_mod()
    results = dr.check(record_parts(info), recs, full=True,
                       tick=record_ticker("Reading the dump"))
    parts = [{"part": r["part"], "status": r["status"], "text": dr.text(r)} for r in results]
    differs = sum(r["status"] in ("differs", "missing") for r in results)
    for p in parts:
        emit("log", level="warn" if p["status"] in ("differs", "missing") else "info",
             text=p["text"])
    return {"parts": parts, "differs": differs,
            "checked": sum(r["status"] != "unrecorded" for r in results)}


def cmd_dump_record(args):
    """Writes the record of the chosen dump's parts that have none into the
    profile; the lines there stay as they are."""
    if len(args) != 1:
        raise Failure("usage", "usage: dump-record <folder>")
    info = game_info(args[0])
    chosen_dump(info)
    dr = dumprec_mod()
    d = profile_dir(args[0])
    try:
        path = dr.record_file(d)
    except dr.RecordError as e:
        raise Failure("bad_record", str(e))
    recs = read_records(info)
    parts = [(p, f) for p, f in record_parts(info) if p not in recs]
    if not parts:
        raise Failure("recorded", "Every part of this dump has a record already.",
                      "To record another dump, delete the dump lines in %s first." % path)
    total = sum(sum(f[2] for f in dr.part_files(p) or []) for _, p in parts)
    done = [0]
    lines = [dr.line(p, r) for p, r in recs.items()]
    tick = record_ticker("Recording the dump")
    for part, folder in parts:
        rec = dr.measure(folder, full=True, tick=lambda n, _t: tick(done[0] + n, total))
        if rec is None or not rec["files"]:
            raise Failure("no_dump", "%s is empty or missing" % dr.part_name(part))
        done[0] += rec["bytes"]
        lines.append(dr.line(part, rec))
    dr.write(path, lines)
    emit("log", level="info", text="Recorded %d parts of the dump in %s." % (len(parts), path))
    return {"file": path, "parts": len(parts)}


# FAT32, the SD card's file system, holds no file of this size or more.
FAT32_FILE_MAX = 4 << 30


def modules_first(info):
    """A game that loads modules whose modules are not fetched yet: its first
    run comes before the shader pack (a title with the game's files is then
    built without it)."""
    return info["loads_modules"] and not (info["local"].get("exefs") and have_modules(info))


def nsp_record(info, path=None):
    """Read the same recovered and verified metadata as the packer."""
    target = path or nsp_path(info)
    if not (os.path.isfile(target + '.json') or os.path.isdir(target + '.publication')):
        return None
    try:
        return script('pack_game', 'pack-game.py').title_info(target)
    except (OSError, ValueError):
        return None


def update_record(info):
    """The record of the title's update (pack-game.py --update): what the
    title holds with it. None without one, or when it is for another build
    of the title than the one built last."""
    if not info["packed"] or not os.path.isfile(update_path(info)):
        return None
    full, record = nsp_record(info) or {}, nsp_record(info, update_path(info))
    return record if record and full.get("id") and record.get("id") == full["id"] else None


def update_offer(info, folder):
    """state's "update" of the title step: can: what changed since the full
    title was built fits an update of it; path and size: the update that is
    there, "" and 0 without one; alone: the next install sends it alone, and
    could send the full title too. And what changed that needs a full title,
    as a sentence, or ""."""
    pg = script("pack_game", "pack-game.py")
    base = pg.update_base(nsp_path(info)) if info["packed"] else None
    can, full = False, ""
    if base:
        d = profile_dir(info["folder"])
        now = pg.packed_record(d, repo=REPO, strict=False, network=fg_held(info))
        if now is not None and pg.update_problem(d, base, now):
            # Else the fix pack, whose shaders the title needs.
            names = pg.update_blockers(base[0]["packed"], now) or ["the shader fix pack"]
            # Another version of the game brings all the other changes.
            full = changes_text([n for n in names if n == "the game's version"] or names)
        elif pictures_outdated(info):
            full = changes_text(["the menu pictures"])
        # Without its NSP and with nothing changed, the title itself is due.
        can = now is not None and not full and (
            os.path.isfile(nsp_path(info)) or title_change(info, base[0], nsp_path(info)) != "")
    path = update_path(info) if update_record(info) else ""
    return {"can": can, "path": path, "size": os.path.getsize(path) if path else 0,
            "alone": bool(path) and titles_to_send(info, folder) == [path] and
            os.path.isfile(nsp_path(info))}, full


def titles_to_send(info, folder, full=False):
    """The NSPs that bring the console's title to what is here: the full
    title, and its update when there is one; the update alone when the
    console got this build of the title before (full: both anyway), or its
    NSP is gone."""
    nsp, record = nsp_path(info), update_record(info)
    if record is None:
        return [nsp]
    done = read_copied(folder)
    on = None if MODULE_DUMP in done else title_before(folder, done)
    has = isinstance(on, dict) and on.get("id") == record["id"]
    return [update_path(info)] if not os.path.isfile(nsp) or (has and not full) else \
        [nsp, update_path(info)]


def title_sent(info, nsp=None):
    """What a copy record keeps of a title that went to the console: the
    newest one here, or one NSP of it."""
    build = (nsp_record(info, nsp) or {}).get("id")
    icon = (nsp_record(info, nsp) or {}).get("icon") if nsp else title_icon(info)
    return dict({"icon": icon}, **({"id": build} if build else {}))


def title_too_big(info, folder):
    """The size of the first NSP to send that a FAT32 card cannot take, or 0."""
    for p in titles_to_send(info, folder):
        if os.path.isfile(p) and os.path.getsize(p) >= FAT32_FILE_MAX:
            return os.path.getsize(p)
    return 0


def nsp_size(info):
    try:
        return os.path.getsize(nsp_path(info))
    except OSError:
        return None


def size_text(n):
    return "%.1f GiB" % (n / (1 << 30)) if n >= 1 << 30 else "%d MB" % max(1, n // 1000000)


def packed_changed(info, held):
    """What a title with the game's files holds that is not as it would be
    built now, as a sentence, or ""."""
    if not isinstance(held, dict):
        return "Built without the game files"
    pg = script("pack_game", "pack-game.py")
    now = pg.packed_record(profile_dir(info["folder"]), repo=REPO, strict=False,
                           network=fg_held(info))
    if held.get("shaders") is None:
        # The title holds the shader pack (the module dump NSP does not).
        return "Built without the shader pack"
    names = pg.packed_changes(held, now)
    shaders = "the shader pack"
    if shaders in names and shaders not in pg.update_blockers(held, now):
        names[names.index(shaders)] = "the shader fix pack"
    return changes_text(names) if names else ""


def title_version(pack_game, folder):
    """The version the title gets now (pack-game.py display_version), or
    None when the profile cannot say."""
    try:
        return pack_game.display_version(pack_game.read_profile(profile_dir(folder)))
    except SystemExit:
        return None


def title_change(info, record, nsp):
    """What changed since the title of this record was built, or "": the
    runtime, the icon or the title's version (a record from before the
    version's holds the runtime's), the choice of what it holds, and for a
    title with the game's files one of them (pack-game.py packed_record)."""
    nso = os.path.join(REPO, "build", "o2n-game.nso")
    pack_game = script("pack_game", "pack-game.py")
    if record is None and info["packed"] and os.path.isfile(nsp):
        # An NSP that came here alone: what it holds is not known.
        return "%s.json is missing" % os.path.basename(nsp)
    # The runtime and icon it was built with: pack-game.py records their
    # SHA-256 next to the NSP. A title from before the runtime's record goes
    # by the files' dates; one from before the icon's may lack a chosen icon.
    if os.path.isfile(nso):
        if record is not None and "runtime" in record:
            stale = record["runtime"] != pack_game.sha256_of(nso)
        else:
            stale = os.path.isfile(nsp) and os.path.getmtime(nso) > os.path.getmtime(nsp)
        if stale:
            return "Ounce2NX has changed"
    icon = info["local"].get("icon", "")
    if record is not None:
        want = title_version(pack_game, info["folder"])
        if record.get("icon") != pack_game.icon_stamp(icon):
            return "The icon has changed"
        if want is not None and \
                record.get("display_version", pack_game.display_version({})) != want:
            return "The version is %s now" % want
    elif icon:
        return "The icon may be missing"
    held = record.get("packed") if record is not None else None
    if info["packed"]:
        return packed_changed(info, held)
    return "Built with the game files" if held is not None else ""


def nsp_state(info, dump_ok, update=False, full=""):
    """(done, detail, waits) of the title step. It is built again when
    something changed since (title_change). An update of it (update_record)
    counts as the title. waits: the steps a title with the game's files needs
    first (dump, shaders, and movies when its menu pictures are to be made
    again); not said when an update can be made (update).
    detail says what changed, and with update_offer's answer (update, full)
    whether an update is enough for it: not for a title without its .base
    file, whatever changed."""
    up = update_record(info)
    nsp = update_path(info) if up else nsp_path(info)
    # An update can be made without the title's NSP, by its record.
    change = title_change(info, up or nsp_record(info), nsp) if update or os.path.isfile(nsp) else ""
    again = change or ("" if os.path.isfile(nsp) else "Not built yet")
    waits = []
    pack = os.path.expanduser(info["local"].get("shader_pack") or "")
    if info["packed"]:
        if not dump_ok:
            waits.append("dump")
        if not (pack and os.path.isfile(pack)):
            waits.append("shaders")
        if pictures_outdated(info):
            waits.append("movies")
    done = not again
    if done:
        detail = nsp
        size = os.path.getsize(nsp)
        if size >= FAT32_FILE_MAX:
            detail += ("\n%s, install it from this computer" % size_text(size))
    elif update and change:
        detail = change + ". Fits a small update"
    elif (full or (change and info["packed"])) and not waits:
        detail = (full or change) + ". Needs a full build"
    else:
        detail = again
    if not done and waits and not update:
        what = {"dump": "the game files", "shaders": "the shader pack",
                "movies": "new menu pictures"}
        detail += "\nNeeds %s first" % \
            " and ".join(what[w] for w in waits)
    return done, detail, waits


# The copy record's entry of the module dump NSP (not a copy part: it is
# only for the first run of a game that loads modules).
MODULE_DUMP = "module_dump"


def changes_text(names):
    """'A, B and C have changed'"""
    text = names[0] if len(names) == 1 else ", ".join(names[:-1]) + " and " + names[-1]
    many = len(names) > 1 or names[0].endswith("patches")
    return "%s%s %s changed" % (text[0].upper(), text[1:], "have" if many else "has")


def dump_nsp_state(info, dump_ok, folder):
    """The module dump NSP for the modules step, while a game that loads
    modules has not saved them: {"path", "done", "detail", "waits",
    "installed", "packed", "changed"}. It is built again when the runtime changed
    since, when the choice of what it holds changed (packed: with the game's
    files; module_dump_packed, else as the title), and with the game's files
    when one of them changed (it holds no shader pack). installed: how it
    went to the console while it is the same file (usb, lan, or copy: to
    the SD card's install/), else None. changed: for one of the runtime
    only, the titles of the game's parts to copy with it (copy_state)."""
    path = module_dump_path(info)
    built = os.path.isfile(path)
    nso = os.path.join(REPO, "build", "o2n-game.nso")
    pg = script("pack_game", "pack-game.py")
    try:
        with open(path + ".json") as f:
            record = json.load(f)
    except (OSError, ValueError):
        record = None
    packed = info["module_dump_packed"]
    why = ""
    if built and packed and not isinstance(record, dict):
        why = "%s.json is missing" % os.path.basename(path)
    record = record if isinstance(record, dict) else {}
    if built and not why and os.path.isfile(nso) and record.get("runtime") != pg.sha256_of(nso):
        why = "Ounce2NX has changed"
    held = record.get("packed")
    if built and not why:
        if packed and not isinstance(held, dict):
            why = "Built without the game files"
        elif packed:
            now = pg.packed_record(profile_dir(info["folder"]), repo=REPO, strict=False,
                                   without_shaders=True)
            names = pg.packed_changes(held, now)
            why = changes_text(names) if names else ""
        elif held is not None:
            why = "Built with the game files"
    waits = ["dump"] if packed and not dump_ok else []
    done = built and not why
    detail = path if done else (why or "Not built yet")
    if waits and not done:
        detail += "\nNeeds the game files first"
    rec = read_copied(folder).get(MODULE_DUMP)
    installed = None
    if done and isinstance(rec, dict) and rec.get("stamp") == file_stamp(path):
        installed = rec.get("installed")
    # Of the runtime only: the game's other parts not on the card as they
    # are now (its copy sends them too), also when the title holds them.
    changed = []
    if not packed:
        changed = [p["title"] for p in copy_state(dict(info, packed=False), folder)
                   if p["id"] != "title" and p["status"] in ("never", "changed")]
    return {"path": path, "done": done, "detail": detail, "waits": waits,
            "installed": installed, "packed": packed, "changed": changed}


def record_module_dump(folder, info, way, stamp):
    """The module dump NSP went to the console: way usb, lan or copy;
    stamp: its file's (file_stamp) from before it went. Its icon: the
    title's after it (title_before) says whether the HOME menu shows an old
    one."""
    done = read_copied(folder)
    done[MODULE_DUMP] = {"stamp": stamp, "time": int(time.time()), "installed": way,
                         "icon": title_icon(info)}
    save_copied(folder, done, read_copied_doc(folder).get("card"))


def title_before(folder, done=None):
    """What the console has of the title before a copy or install: the
    title's record, the one from before its file was removed on the card,
    else the module dump NSP's (the same title ID, installed for the game's
    first run). None: nothing yet."""
    done = read_copied(folder) if done is None else done
    for rec in (done.get("title"), read_copied_doc(folder).get("removed_title"),
                done.get(MODULE_DUMP)):
        if isinstance(rec, dict):
            return rec
    return None


def forget_module_dump(folder):
    """The title went to the console: it replaces the module dump NSP."""
    done = read_copied(folder)
    if done.pop(MODULE_DUMP, None) is not None:
        save_copied(folder, done, read_copied_doc(folder).get("card"))


def forget_build(folder):
    """Which build of the title the console has is not known any more
    (titles_to_send)."""
    doc = read_copied_doc(folder)
    done, removed = read_copied(folder), doc.get("removed_title")
    for rec in (done.get("title"), removed):
        if isinstance(rec, dict):
            rec.pop("id", None)
    save_copied(folder, done, doc.get("card"), removed if isinstance(removed, dict) else True)


def drop_module_dump(info):
    """After the modules are fetched: the module dump NSP goes (it is of no
    use then, and a packed one is as large as the game). Its record stays
    until the title replaces it on the console (title_before). The paths
    removed."""
    gone = []
    path = module_dump_path(info)
    for p in (path, path + ".json"):
        try:
            os.remove(p)
            gone.append(p)
        except FileNotFoundError:
            pass
    return gone


def cmd_state(args):
    if len(args) != 1:
        raise Failure("usage", "usage: state <folder>")
    info = game_info(args[0])
    checks = {c["id"]: c for c in doctor_checks()}
    steps = []

    def step(sid, title, ok, detail, needs=()):
        blocked = [n for n in needs if checks.get(n, {}).get("status") not in ("ok", None)]
        steps.append({"id": sid, "title": title,
                      "status": "done" if ok else ("blocked" if blocked else "todo"),
                      "detail": detail,
                      "needs": [checks[n]["title"] for n in blocked]})

    dump_ok, detail = dump_check(info)
    step("dump", "Game files", dump_ok, detail)
    # The profile's record of the dump (dump-check, dump-record).
    steps[-1]["record"] = record_state(info)
    if info["loads_modules"]:
        have = bool(info["local"].get("exefs")) and have_modules(info)
        step("modules", "Modules", have,
             dump_paths(info)[2] if have else "Not fetched yet")
        if not have:
            # The game's first run: from the module dump NSP, made and sent
            # on this step (the title, the last step, carries the pack).
            steps[-1]["dump_nsp"] = dump_nsp_state(info, dump_ok, args[0])
    job = read_job(args[0], job_version(args[0]))
    ok, detail = pack_state(info, args[0])
    step("shaders", "Shader pack", ok, detail,
         needs=("shader_tools", "dotnet", "shader_python"))
    # Steps it waits for (cmd_shaders refuses to start without them).
    steps[-1]["waits"] = (["modules"] if info["loads_modules"] and not
                          (info["local"].get("exefs") and have_modules(info)) else [])
    # The title is the last step before the copy, whatever it holds (one
    # with the game's files carries the shader pack); its place never
    # changes.
    offer, full = update_offer(info, args[0])
    nsp_ok, nsp_detail, nsp_waits = nsp_state(info, dump_ok, offer["can"], full)
    step("nsp", "Title", nsp_ok, nsp_detail,
         needs=("keys", "runtime", "hacbrewpack", "switch_tools"))
    # The steps it waits for: a title with the game's files carries the
    # dump and the shader pack.
    steps[-1]["waits"] = nsp_waits
    steps[-1]["packed"] = info["packed"]
    steps[-1]["update"] = offer
    nxt = next((s["id"] for s in steps if s["status"] != "done"), None)
    movies = movies_state(info, args[0])
    movies["unfinished"] = movies_unfinished(args[0], info)
    # What the game needs to run that is not there yet: the front end says
    # so on the game's page and before a copy (it does not stop either).
    warnings = []
    # A pack to build again (another dump, a new compiler) is the step's
    # own message: the game still has one.
    spack = os.path.expanduser(info["local"].get("shader_pack") or "")
    if not spack or not os.path.isfile(spack):
        warnings.append({"id": "shaders", "text": "The game does not run without its shader pack"})
    if movies["status"] == "missing":
        warnings.append({"id": "movies", "text": movies["text"]})
    elif movies["status"] in ("incomplete", "no_file"):
        warnings.append({"id": "movies", "text": movies["text"]})
    con = checks.get("console", {})
    copy = {"parts": copy_state(info, args[0]),
            "needs": [con["title"]] if con.get("status") not in ("ok", None) else [],
            # The version the console starts (a profile of several), as the
            # last card read found it; None when not known.
            "card_version": card_version(info, args[0])}
    return {"game": info, "steps": steps, "next": nxt, "job": job,
            "movies": movies, "warnings": warnings,
            # Optional, so not among the steps: nothing waits for it.
            "frame_generation": fg_state() if info["frame_generation"] else None,
            "work": job_dir(args[0]), "copy": copy, "nsp": nsp_path(info),
            # Its size in bytes (None: not built); a title of FAT32_FILE_MAX
            # or more is installed from this computer.
            "nsp_size": nsp_size(info),
            "dump_choices": dump_choices(info),
            "dlc": dlc_state(info),
            "pack_target": profile_mod().pack_path(args[0], work_version(args[0])) or
            os.path.join(job_dir(args[0]), "shaders.pack"),
            # Remove: the card's parts (all offered) and the app's files here.
            "remove": {"card": remove_card_rows(info, args[0]),
                       "local": local_remove_state(args[0], info),
                       "profile": removable_profile(args[0])}}


def cmd_set_local(args):
    if len(args) < 2:
        raise Failure("usage", "usage: set-local <folder> key=value ...")
    d = profile_dir(args[0])
    pm = profile_mod()
    want = {}
    for a in args[1:]:
        if "=" not in a:
            raise Failure("usage", "%r is not key=value" % a)
        k, v = a.split("=", 1)
        if k not in pm.LOCAL_KEYS:
            raise Failure("bad_key", "%s is not a local.ini key (%s)" %
                          (k, ", ".join(pm.LOCAL_KEYS)))
        if "\n" in v or "\r" in v:
            raise Failure("bad_value", "a value cannot hold a line break")
        if k == "handheld_clocks":
            if v and v not in pm.CLOCKS:
                raise Failure("bad_value", "handheld_clocks must be one of: " + ", ".join(pm.CLOCKS))
            want[k] = v
            continue
        if k in pm.UNUSED_LOCAL_KEYS and k not in pm.MOVIE_DEFAULTS:
            # No longer read: only its removal is taken.
            if v:
                raise Failure("bad_key", "%s is no longer used: the settings app picks the "
                              "performance profile" % k)
            want[k] = ""
            continue
        if k in pm.MOVIE_DEFAULTS:
            problem = v and pm.movie_problem(k, v)
            if problem:
                raise Failure("bad_value", problem)
            want[k] = "" if v == pm.MOVIE_DEFAULTS[k] else v
            continue
        if k == "dlc_off":
            try:
                want[k] = " ".join(sorted(set(script("sdftp", "sdftp.py").dlc_off_list(v))))
            except ValueError as e:
                raise Failure("bad_value", "dlc_off: %s" % e)
            continue
        if k == "packed":
            if v not in ("on", "off", ""):
                raise Failure("bad_value", "packed must be on or off")
            want[k] = v  # empty: the default, off
            continue
        if k == "module_dump_packed":
            if v not in ("on", "off", ""):
                raise Failure("bad_value", "module_dump_packed must be on or off")
            want[k] = v  # empty: as the title's choice
            continue
        v = pm.user_path(v)
        want[k] = os.path.abspath(v) if v else ""
        if name_problem(want[k]):
            raise Failure("bad_value", name_problem(want[k]), "Rename the folder")
    if want.get("icon"):
        # The same rule as make game (pack-game.py), told now rather than at
        # the build.
        try:
            with open(want["icon"], "rb") as f:
                problem = script("pack_game", "pack-game.py").icon_problem(f.read())
        except OSError as e:
            raise Failure("bad_icon", "cannot read %s (%s)" % (want["icon"], e.strerror))
        if problem:
            raise Failure("bad_icon", "%s: %s" % (want["icon"], problem),
                          "Use a 256x256 JPEG (baseline, up to 128 KiB)")
    # A profile of several versions keeps each version's packs: those of the
    # version chosen before stay with it (packs.json in its work folder),
    # the new one's come back.
    swap = None
    if "exefs" in want and pm.versions(d):
        old_v, new_v = pm.local_version(d), pm.version_for(d, want["exefs"])
        if old_v != new_v:
            keys = read_keys(d)[0]
            back = read_kept(args[0], new_v)
            swap = (old_v, {k: keys[k] for k in PACK_KEYS if keys.get(k)}, new_v)
            for k in PACK_KEYS:
                want.setdefault(k, back.get(k, ""))
    path = os.path.join(d, pm.LOCAL_NAME)
    # The dump before, whose fetched modules may come along.
    was = game_info(args[0])["local"].get("exefs") if want.get("exefs") else ""
    try:
        # A new local.ini starts as the template (games/local.ini.template).
        with open(path if os.path.isfile(path) else pm.TEMPLATE) as f:
            lines = f.read().splitlines()
    except OSError as e:
        raise Failure("no_template", "cannot read %s (%s)" % (e.filename, e.strerror))
    for k, v in want.items():
        # (None: a repeated line of an earlier key, dropped.)
        live = [i for i, l in enumerate(lines) if l is not None and
                re.match(r"\s*%s\s*=" % k, l)]
        # The template's own line for the key: '# key = /path/to/...'.
        tmpl = [i for i, l in enumerate(lines) if l is not None and
                re.match(r"#\s*%s\s*=" % k, l)]
        line = ("%s = %s" % (k, v)) if v else "# %s = " % k
        if live:
            for i in live[1:]:
                lines[i] = None
            lines[live[0]] = line
        elif v and tmpl:
            lines[tmpl[-1]] = line
        elif v:
            lines.append(line)
    text = "\n".join(l for l in lines if l is not None) + "\n"
    tmp = "%s.%d.tmp" % (path, os.getpid())
    with open(tmp, "w") as f:
        f.write(text)
    replace_file(tmp, path)
    if swap:
        write_kept(args[0], swap[0], swap[1])
        write_kept(args[0], swap[2], {})
    if was and want.get("exefs"):
        carry_modules(was, want["exefs"])
    return {"local": game_info(args[0])["local"]}


# --- DLC ----------------------------------------------------------------
# The game's DLC (add-on content), found by scripts/sdftp.py's dlc_items in
# the folder local.ini's dlc names, else in dlc/ of the game's dump folder.

def dlc_scan(info):
    """(the folder the DLC are found in, or "", sdftp dlc_items)."""
    sd = script("sdftp", "sdftp.py")
    local = info["local"]
    root = os.path.expanduser(local.get("dlc") or "") or sd.dlc_default(local.get("exefs") or "")
    if not root or not os.path.isdir(root):
        return root, []
    off = [w for w in (local.get("dlc_off") or "").split() if sd.DLC_ID_RE.fullmatch(w)]
    pid = sd.npdm_program_id(dump_paths(info)[0]) if local.get("exefs") else None
    return root, sd.dlc_items(root, pid, off)


def dlc_built(items, on_only=False):
    """What a shader pack holds of the DLC: [[id, version, files, bytes]] of
    every DLC with content, on or off, so one turned on at the console is in
    the pack already (on_only: of the DLC that are on)."""
    return [[d["id"], d["version"], d["files"], d["bytes"]] for d in items
            if d["kind"] == "content" and (d["on"] or not on_only)]


JOB_DLC_ENV = "O2N_JOB_DLC"  # the DLC a shader job reads, as when it started


def job_dlc(info):
    """[(index, romfs folder, dlc_built entry)] of every DLC with content."""
    return [(d["index"], d["romfs"], [d["id"], d["version"], d["files"], d["bytes"]])
            for d in dlc_scan(info)[1] if d["kind"] == "content"]


DLC_PACKAGES = (".nsp", ".nsz")  # files the DLC step does not read


def dlc_packages(root):
    """How many package files (NSP) are in the DLC folder itself."""
    try:
        return sum(1 for e in os.scandir(root)
                   if e.name.lower().endswith(DLC_PACKAGES) and e.is_file())
    except OSError:
        return 0


def dlc_state(info):
    """The DLC for state: {"root", "chosen", "status", "items", "packages"}.
    root: the folder they are found in; chosen: local.ini's dlc ("" when
    the dump folder's dlc/ is taken); status: found, none (no DLC there) or
    missing (the folder chosen is not there); items: id, index, version,
    bytes, files, kind (content, unlock, refused), why (for refused) and
    on (copied; content and unlock alike; every DLC with content is read for
    shaders);
    packages: the package files (NSP) in the folder itself, which are not
    read."""
    chosen = info["local"].get("dlc") or ""
    root, items = dlc_scan(info)
    status = ("missing" if chosen and not os.path.isdir(os.path.expanduser(chosen)) else
              "found" if items else "none")
    return {"root": root, "chosen": chosen, "status": status,
            "items": [{k: d[k] for k in ("id", "index", "version", "bytes", "files", "kind",
                                         "why", "on")} for d in items],
            "packages": dlc_packages(root) if root else 0}


# --- building -----------------------------------------------------------

def build_runtime_nsp(args):
    if len(args) != 1:
        raise Failure("usage", "usage: build-nsp <folder>")
    if REPO != OWN_REPO:
        raise Failure("other_repo", "build-nsp builds in this checkout only")
    d = profile_dir(args[0])
    check_output()
    refuse_wrong_dump(game_info(args[0]))
    emit("progress", task="nsp", done=0, total=1, unit="steps", text="Packing the title")
    pg = script("pack_game", "pack-game.py")
    with scripts_output():
        pg.cmd_pack([d])
    nsp = nsp_path(game_info(args[0]))
    if hasattr(os, "sync"):
        os.sync()  # WSL can stop right after the app closes
    emit("progress", task="nsp", done=1, total=1, unit="steps", text="Packed")
    return {"nsp": nsp, "size": os.path.getsize(nsp)}


def cmd_build_nsp(args):
    anyway = ANYWAY in args
    args = [a for a in args if a != ANYWAY]
    if len(args) not in (1, 2) or (len(args) == 2 and args[1] not in ("module-dump", "update")):
        raise Failure("usage", "usage: build-nsp <folder> [module-dump | update] [%s]" % ANYWAY)
    if REPO != OWN_REPO:
        raise Failure("other_repo", "build-nsp builds in this checkout only")
    d = profile_dir(args[0])
    info = game_info(args[0])
    if len(args) == 1 and "packed" not in info:
        return build_runtime_nsp(args)
    check_titles()
    update, dump = args[1:] == ["update"], args[1:] == ["module-dump"]
    if info["packed"] and not dump:
        refuse_old_pictures(info)
    if update:
        # It takes nothing from the dump.
        if not update_offer(info, args[0])[0]["can"]:
            raise Failure("no_update", "This change needs a full title", "Build the full title")
    else:
        refuse_wrong_dump(info)
    if dump and not modules_first(info):
        raise Failure("no_module_dump", "This game needs no module dump", "Build the title")
    argv, total = [d] + (["--module-dump"] if dump else []), 1
    # The module dump NSP has its own choice of what it holds.
    packed = info["module_dump_packed"] if dump else info["packed"]
    if dump and not info["local"].get("module_dump_packed"):
        # Built as the title's choice says: from now on its own, so a change
        # of the title's choice leaves it as it is.
        cmd_set_local([args[0], "module_dump_packed=" + ("on" if packed else "off")])
    network = None
    if update:
        total = 100
        if info["frame_generation"]:
            network = fg_for_game("The title")
    elif packed:
        ok, why = dump_check(info)
        if not ok:
            raise Failure("no_dump", why, "Choose the game files first")
        pack = os.path.expanduser(info["local"].get("shader_pack") or "")
        have = bool(pack) and os.path.isfile(pack)
        # The module dump NSP goes without the pack (it needs the modules).
        if not have and not dump:
            raise Failure("no_shader_pack", "The shader pack is not built",
                          "Build the shader pack first")
        check_record(info, ("exefs", "romfs", "dlc"), anyway)
        total = 100
        if info["frame_generation"] and not dump:
            network = fg_for_game("The title")
        # Its RomFS, hacbrewpack's RomFS image and NCA: in the work folder.
        os.environ["O2N_WORK"] = work_root()

    def progress(text, percent, secs=None):
        extra = {} if secs is None else {"eta": int(secs), "left": time_left_text(secs)}
        emit("progress", task="nsp", done=percent, total=total, unit="%", text=text, **extra)
    # Said both ways: pack-game.py goes by local.ini only without a flag.
    argv += ["--update" if update else "--packed" if packed else "--runtime-only"]
    if network and network != "failed":
        argv += ["--network", network]
    unit = "%" if packed else "steps"
    emit("progress", task="nsp", done=0, total=total, unit=unit, text="Packing the title")
    pg = script("pack_game", "pack-game.py")
    with scripts_output(), stop_cleans_up():
        pg.cmd_pack(argv, progress=progress if packed else None)
    nsp = (module_dump_path if dump else update_path if update else nsp_path)(game_info(args[0]))
    sync_disk()  # on the disk before a push: WSL can stop right after the app closes
    emit("progress", task="nsp", done=total, total=total, unit=unit, text="Packed")
    size = os.path.getsize(nsp)
    return {"nsp": nsp, "size": size, "packed": packed, "module_dump": dump, "update": update,
            "network_pack": "failed" if network == "failed" else "packed" if network else None,
            "too_big": size >= FAT32_FILE_MAX}



def build_env():
    """What scripts/env.sh sets for a build: devkitPro on the PATH."""
    env = dict(os.environ)
    dkp = devkitpro_dir()
    env["DEVKITPRO"] = dkp
    env["DEVKITARM"] = os.path.join(dkp, "devkitARM")
    env["DEVKITA64"] = os.path.join(dkp, "devkitA64")
    env["PATH"] = os.pathsep.join([os.path.join(dkp, "tools", "bin"),
                                   os.path.join(dkp, "devkitA64", "bin"), env.get("PATH", "")])
    return env


def stream(argv, env, step):
    """Runs a build step in the checkout, its output as log lines; a
    failure names the last error line. It stays in the engine's process
    group, so a stop ends it too. Its length is unknown (total 0)."""
    emit("progress", task="app", done=0, total=0, unit="steps", text=step)
    tail = []
    first = None  # the first compiler or build tool error: the cause
    last = 0.0
    p = subprocess.Popen(argv, cwd=REPO, env=env, stdin=subprocess.DEVNULL,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                         errors="replace")
    for line in p.stdout:
        line = redact(line.rstrip())
        if not line:
            continue
        emit("log", level="info", text=line)
        tail = (tail + [line])[-40:]
        if first is None and re.search(r": (fatal )?error:|^FAILED:|^CMake Error", line):
            first = line
        if time.time() - last > 0.25:
            last = time.time()
            emit("progress", task="app", done=0, total=0, unit="steps",
                 text="%s: %s" % (step, line[:90]))
    rc = p.wait()
    if rc:
        # make's own "*** ... Error 2" lines only repeat that a step failed.
        err = [l for l in tail if re.search(r"error|fail|not found|missing", l, re.I) and
               not re.match(r"\S*make(\[\d+\])?: \*\*\*", l)]
        why = first or (err or tail or ["exit %d" % rc])[-1]
        raise Failure("build_failed", "%s stopped: %s" % (step, why),
                      "See Activity for details")


def cmd_build_app(args):
    """The runtime and the settings app from source: scripts/bootstrap.sh
    checks devkitPro, fetches borealis (once) and ends with make app."""
    if args:
        raise Failure("usage", "usage: build-app")
    if os.name == "nt":
        raise Failure("not_supported", "Building from source works on Linux and macOS only",
                      "See docs/building.md")
    if " " in REPO:
        raise Failure("bad_folder", "make cannot build in a folder with a space in its path: %s" %
                      REPO)
    checks = {c["id"]: c for c in doctor_checks()}
    missing = [checks[i]["title"] for i in ("devkitpro", "make", "cmake", "ninja")
               if checks.get(i, {}).get("status") != "ok"]
    if missing:
        raise Failure("no_tools", "Missing: %s" % ", ".join(missing), fix_for("devkitpro"))
    env = build_env()
    stream(["bash", os.path.join("scripts", "bootstrap.sh")], env, "Building")
    made = {"runtime": os.path.join(REPO, "build", "o2n-game.nso"),
            "settings_app": os.path.join(REPO, "build", "Ounce2NX.nro")}
    gone = [p for p in made.values() if not os.path.isfile(p)]
    if gone:
        raise Failure("build_failed", "The build made no %s" % " and ".join(gone),
                      "See Activity for details")
    emit("progress", task="app", done=1, total=1, unit="steps", text="Built")
    return made


def shader_tools_current(uam, xlate):
    """Check an installed toolkit manifest or the source build stamp."""
    manifest = os.path.join(REPO, "external", "toolkit.json")
    try:
        if os.path.isfile(manifest):
            with open(manifest, encoding="utf-8") as f:
                files = json.load(f)["files"]
            names = [n for n in files if n.startswith("external/xlate/")]
            compiler = os.path.relpath(uam, REPO).replace(os.sep, "/")
            if not names or "external/xlate/o2n_xlate.dll" not in names or compiler not in files:
                return False, "Toolkit manifest is incomplete; reinstall the toolkit."
            for name in names + [compiler]:
                if any(part in ("", ".", "..") for part in name.split("/")):
                    return False, "Toolkit manifest has an invalid path; reinstall the toolkit."
                path = os.path.join(REPO, *name.split("/"))
                with open(path, "rb") as f:
                    digest = hashlib.file_digest(f, "sha256").hexdigest() if hasattr(hashlib, "file_digest") else hashlib.sha256(f.read()).hexdigest()
                if digest != files[name]:
                    return False, "Shader tools differ from the toolkit manifest; reinstall the toolkit."
            return True, "Shader tools match the toolkit manifest."
        roots = ("tools/shaders/xlate", "third_party/ryujinx-shader")
        if not all(os.path.isdir(os.path.join(REPO, p)) for p in roots):
            return False, "Shader tool build information is missing; rebuild or reinstall the toolkit."
        build_script = os.path.join(REPO, "scripts", "build-shader-tools.sh")
        with open(build_script, encoding="utf-8") as f:
            commit = re.search(r"^UAM_COMMIT=([0-9a-f]+)$", f.read(), re.M).group(1)
        paths = []
        for root in roots:
            for base, dirs, names in os.walk(os.path.join(REPO, root)):
                dirs[:] = [d for d in dirs if d not in ("bin", "obj")]
                paths.extend(os.path.relpath(os.path.join(base, n), REPO).replace(os.sep, "/")
                             for n in names if not n.endswith(".pyc"))
        h = hashlib.sha256((commit + "\n").encode())
        for name in sorted(paths, key=lambda s: s.encode("utf-8")):
            with open(os.path.join(REPO, *name.split("/")), "rb") as f:
                digest = hashlib.sha256(f.read()).hexdigest()
            h.update((digest + "  " + name + "\n").encode("utf-8"))
        with open(os.path.join(os.path.dirname(xlate), ".o2n-stamp"), encoding="utf-8") as f:
            stamp = f.read().strip()
        if not re.fullmatch(re.escape(h.hexdigest()[:16]) + r"-sc[01]-map-nolink(?:-win-x64)?", stamp):
            return False, "Shader translator is out of date; rebuild shader tools."
        return True, "Shader translator matches its source build stamp."
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return False, "Cannot verify shader tools; rebuild or reinstall the toolkit."


def folder_for(name):
    """A free games/ folder for a game named `name`: its letters and digits,
    lower case, words joined by dashes; -2, -3, ... when that is taken."""
    base = re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")[:56] or "game"
    folder, n = base, 2
    while os.path.exists(os.path.join(games_dir(), folder)):
        folder, n = "%s-%d" % (base, n), n + 1
    return folder


def profile_of_dump(exefs):
    """The folder of a profile here that is made for this dump's game: its
    chosen dump is the same game (program ID), or its module_id lines name
    this dump's code. None if there is none."""
    pm, pg = profile_mod(), script("pack_game", "pack-game.py")
    pid = pg.game_program_id(exefs)
    d = games_dir()
    for folder in sorted(os.listdir(d)) if os.path.isdir(d) else []:
        pdir = os.path.join(d, folder)
        if not os.path.isfile(os.path.join(pdir, "profile.ini")):
            continue
        theirs = pm.local_exefs(pdir)
        if pid is not None and theirs and os.path.isdir(os.path.expanduser(theirs)) and \
                pg.game_program_id(os.path.expanduser(theirs)) == pid:
            return folder
        for v in pm.versions(pdir) or [None]:
            try:
                ids = [m for m, _ in pm.module_ids(pdir, v) if not m.startswith("nro")]
                if ids and pm.dump_mismatch(pdir, exefs, v) is None and \
                        all(pm.nso_module_id(os.path.join(exefs, m)) is not None for m in ids):
                    return folder
            except pm.ProfileError:
                break
    return None


def is_nup(path):
    try:
        with open(path, "rb") as f:
            return f.read(3) == b"NUP"
    except OSError:
        return False


def nup_version(package):
    """The profile version for a NUP package."""
    return 0 if package["kind"] == "base" else package["version"]


def new_game_nup(nup):
    """(version, exefs in a temporary folder, that folder) for a new game
    from a NUP: the selected program's newest version, with only its code
    written out (the game's page then extracts it all, as nup)."""
    tmp = tempfile.mkdtemp(prefix="o2n-new-game-")
    try:
        r = nup_tool(["extract", nup, tmp, "--only", "exefs"])
        return nup_version(r), r["exefs"], tmp
    except BaseException:
        shutil.rmtree(tmp, ignore_errors=True)
        raise


def make_new_game(exefs, name, version=None):
    """The profile for the game at `exefs`, named `name`, unless a profile
    here is made for it: {"folder", "name"}."""
    same = profile_of_dump(exefs)
    if same:
        raise Failure("exists", "%s in the list is this game." % game_info(same)["name"])
    folder = folder_for(name)
    pdir = os.path.join(games_dir(), folder)
    cmd = [sys.executable, "-I", "-X", "utf8", os.path.join(SCRIPTS, "pack-game.py"), "new"]
    if version is not None:
        cmd += ["--version", str(version)]
    cmd += ["--", exefs, name, folder, pdir]
    r = subprocess.run(cmd, stdin=subprocess.DEVNULL, capture_output=True, encoding="utf-8",
                       errors="replace", creationflags=CREATE_NO_WINDOW)
    if r.returncode != 0:
        if os.path.isdir(pdir) and not os.path.exists(os.path.join(pdir, "profile.ini")):
            shutil.rmtree(pdir, ignore_errors=True)
        lines = [l for l in (r.stderr or r.stdout).splitlines() if l.strip()]
        why = lines[-1] if lines else "exit %d" % r.returncode
        raise Failure("new_failed", why[len("pack-game: "):] if why.startswith("pack-game: ")
                      else why)
    # Downloaded checkouts have no Git index to distinguish bundled games.
    if not os.path.lexists(os.path.join(REPO, ".git")):
        with open(os.path.join(pdir, "profile.ini"), "a", encoding="utf-8", newline="\n") as f:
            f.write("\n" + USER_PROFILE + "\n")
    return {"folder": folder, "name": name}


def venv_python(venv):
    if os.name == "nt":
        paths = [os.path.join(venv, folder, name) for folder, name in
                 (("Scripts", "python.exe"), ("bin", "python.exe"), ("bin", "python3.exe"))]
        return next((path for path in paths if os.path.isfile(path)), paths[0])
    return os.path.join(venv, "bin", "python3")


def extractor_identity(extract):
    bundled = os.path.join(REPO, "tools", "shaders", "o2n_shextract.py")
    if os.path.normcase(os.path.abspath(extract)) != os.path.normcase(bundled):
        return {"extractor": file_hash(extract)}
    spec = importlib.util.spec_from_file_location("o2n_shextract", bundled)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    if not hasattr(mod, "EXTRACT_FORMAT"):  # an older bundled extractor
        return {"extractor": file_hash(extract)}
    return {"extract_format": mod.EXTRACT_FORMAT}


def extraction_reusable(had, want, extract_dir, info):
    if not isinstance(had, dict):
        return False
    if "extract_format" in want:
        version = want["extract_format"]
        compatible = (had.get("extract_format") == version or
                      ("extract_format" not in had and version == 1 and
                       had.get("extractor", had.get("extract")) in EXTRACT_FORMAT_1))
    else:
        compatible = "extract_format" not in had and had.get("extractor") == want["extractor"]
    dump = had.get("dump")
    if not (compatible and dump == (place_stamp(info) if old_stamp(dump) else want["dump"])
            and all(os.path.isfile(os.path.join(extract_dir, n))
                    for n in ("summary.txt", "shaders.tsv"))):
        return False
    try:
        with open(os.path.join(extract_dir, "shaders.tsv"), "rb") as f:
            return bool(f.readline() and f.readline())
    except OSError:
        return False


def romfs_source_stamp(root, overlay):
    """Fingerprint the files actually selected by the overlay."""
    files = {rel.replace(os.sep, "/"): os.path.join(root, rel)
             for rel, _ in asset_files(root)}
    if overlay:
        files.update({rel.replace(os.sep, "/"): os.path.join(overlay, rel)
                      for rel, _ in asset_files(overlay)})
    digest = hashlib.sha256()
    for rel, path in sorted(files.items()):
        digest.update(rel.encode("utf-8") + b"\0")
        content = hashlib.sha256()
        with open(path, "rb") as f:
            for block in iter(lambda: f.read(1024 * 1024), b""):
                content.update(block)
        digest.update(content.digest())
    return {"root": root, "digest": digest.hexdigest()}


def shader_job_options():
    jobs = os.environ.get("O2N_SHADER_JOBS", "").strip()
    return ["-j", str(int(jobs))] if jobs.isascii() and jobs.isdigit() and int(jobs) > 0 else []


def romfs_copy_layout(sd, card, folder, result):
    if not isinstance(result, dict) or not isinstance(result.get("version"), int):
        return result
    result = dict(result)
    if result.get("image_id") is not None:
        result["layout"] = "image"
    else:
        dest = sd.romfs_destination(folder, result["version"])
        index = dest + "/" + sd.ROMFS_PACK_DIR + "/" + sd.ROMFS_PACK_INDEX
        result["layout"] = "indexed" if card.size(index) is not None else "loose"
    return result


def romfs_index_complete(sd, card, directory):
    index = directory + "/" + sd.ROMFS_PACK_INDEX
    size = card.size(index)
    if not size or size > 64 * 1024 * 1024:
        return False
    data = card.read(index)
    if data is None or len(data) != size:
        return False
    try:
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "index")
            with open(path, "wb") as f:
                f.write(data)
            sizes, _ = sd.o2n_romfs_pack.read_index(path)
        return all(card.size(directory + "/" + str(i)) == n for i, n in enumerate(sizes))
    except (OSError, ValueError, UnicodeError, sd.o2n_romfs_pack.Error):
        return False


def romfs_copy_present(sd, card, folder, record, targets):
    pack = sd.o2n_romfs_pack
    version = record.get("version")
    if isinstance(version, int) and "image_id" in record:
        dest = sd.romfs_destination(folder, version)
        image = dest + "/" + pack.IMAGE_DIR
        image_id = record["image_id"]
        if image_id is not None:
            return sd.image_complete(card, image, image_id)
        if card.size(image + "/" + pack.MANIFEST) is not None:
            return False
        indexed = dest + "/" + sd.ROMFS_PACK_DIR
        layout = record.get("layout")
        if layout == "indexed":
            return romfs_index_complete(sd, card, indexed)
        if layout == "loose":
            return (card.size(indexed + "/" + sd.ROMFS_PACK_INDEX) is None and
                    card.is_dir(dest + "/romfs"))
        if layout is not None:
            return False
        if card.size(indexed + "/" + sd.ROMFS_PACK_INDEX) is not None:
            return romfs_index_complete(sd, card, indexed)
        return card.is_dir(dest + "/romfs")
    # Older records only stored the source path. Check the representations
    # the card has, and require a complete image wherever it takes precedence.
    for part, path in targets:
        if part != "romfs":
            continue
        if path.endswith("/" + pack.IMAGE_DIR):
            if sd.image_complete(card, path):
                return True
        elif path.endswith("/" + sd.ROMFS_PACK_DIR):
            image = path.rsplit("/", 1)[0] + "/" + pack.IMAGE_DIR
            if (card.size(image + "/" + pack.MANIFEST) is None and
                    romfs_index_complete(sd, card, path)):
                return True
        else:
            image = path.rsplit("/", 1)[0] + "/" + pack.IMAGE_DIR
            indexed = path.rsplit("/", 1)[0] + "/" + sd.ROMFS_PACK_DIR
            if (card.is_dir(path) and card.size(image + "/" + pack.MANIFEST) is None and
                    card.size(indexed + "/" + sd.ROMFS_PACK_INDEX) is None):
                return True
    return False


def linked(path):
    return os.path.islink(path) or (os.name == "nt" and os.path.lexists(path) and
                                    os.lstat(path).st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT)


def removable_profile(folder):
    """Only a plain user profile. Protect custom patches, dumps and unknown files."""
    d = profile_dir(folder)
    try:
        if linked(games_dir()) or linked(d) or folder not in os.listdir(games_dir()):
            return False
        with os.scandir(d) as items:
            contents = list(items)
        for item in contents:
            if linked(item.path):
                return False
            if item.name == "patches" and item.is_dir() and not os.listdir(item.path):
                continue
            if item.name not in ("profile.ini", "local.ini", COPIED_NAME) or not item.is_file():
                return False
        if os.path.lexists(os.path.join(REPO, ".git")):
            # Query the whole folder, including staged files. Fail closed if
            # Git is unavailable or cannot read the checkout.
            result = subprocess.run(["git", "-C", REPO, "ls-files", "--", "games/" + folder],
                                    capture_output=True, timeout=10, creationflags=CREATE_NO_WINDOW)
            return result.returncode == 0 and not result.stdout
        with open(os.path.join(d, "profile.ini"), encoding="utf-8") as f:
            return USER_PROFILE in f.read().splitlines()
    except (OSError, UnicodeError, subprocess.SubprocessError):
        return False


def movie_parallelism():
    available = getattr(os, "process_cpu_count", os.cpu_count)() or 2
    try:
        budget = int(os.environ.get("O2N_MOVIE_THREADS", ""))
    except ValueError:
        budget = available
    budget = min(available, budget) if budget > 0 else available
    threads = budget if budget < 8 else 4
    return min(4, budget // threads), threads


def movie_speed():
    speed = os.environ.get("O2N_MOVIE_SPEED", "").strip()
    return int(speed) if speed in ("2", "3", "4") else 2


def movie_progress_line(line):
    prefix = "o2n_movies: progress "
    if not line.startswith(prefix):
        return False
    try:
        data = json.loads(line[len(prefix):])
    except ValueError:
        return False
    if not isinstance(data, dict) or not {"phase", "done", "total"} <= data.keys():
        return False
    fields = ("phase", "done", "total", "unit", "unit_key", "text", "fraction", "eta_sec")
    emit("progress", task="movies", **{key: data[key] for key in fields if key in data})
    return True


ASSET_PROTECTED = ("ui", "font", "bustup", "bust_up", "bust-up", "lut")
ASSET_TEXTURES = (".bntx", ".bntx.zst", ".bfres.zst", ".ucas")
ASSET_AUDIO = (".wav", ".ogg", ".opus", ".wem", ".bnk", ".pck", ".awb", ".acb",
               ".bfstm", ".bfwav", ".bfsar", ".hca", ".mp3", ".flac", ".adpcm")
MIB = 1 << 20


def asset_root(folder):
    profile_dir(folder)
    pin_version(folder)
    info = game_info(folder)
    root = dump_paths(info)[1]
    if not info["local"].get("exefs") or not os.path.isdir(root):
        raise Failure("no_dump", "Choose an extracted dump with a RomFS folder first.")
    return os.path.realpath(root)


def asset_files(root):
    def fail(error):
        raise error

    for folder, dirs, names in os.walk(root, onerror=fail):
        dirs[:] = [d for d in dirs if not linked(os.path.join(folder, d))]
        for name in names:
            path = os.path.join(folder, name)
            if not linked(path) and os.path.isfile(path):
                yield os.path.relpath(path, root), os.path.getsize(path)


def cmd_audit_assets(args):
    """Inventory large containers. Only standalone BNTX contributes to potential savings."""
    if len(args) != 1:
        raise Failure("usage", "usage: audit-assets <folder>")
    root = asset_root(args[0])
    total = candidates = protected = trimmable = audio = 0
    for i, (relative, size) in enumerate(asset_files(root)):
        if i % 512 == 0:
            emit("progress", task="audit-assets", done=i, total=0, unit="files", text="Scanning RomFS")
        name = relative.lower()
        if size < MIB or not name.endswith(ASSET_TEXTURES + ASSET_AUDIO):
            continue
        total += size
        if any(token in name for token in ASSET_PROTECTED):
            protected += 1
            continue
        candidates += 1
        if name.endswith(ASSET_AUDIO):
            audio += size
        elif name.endswith((".bntx", ".bntx.zst")):
            trimmable += size
    # Rough planning estimate only. Compressed size and mip coverage vary.
    return dict(total_mib=round(total / MIB, 2), candidate_count=candidates, protected_count=protected,
                audio_mib=round(audio / MIB, 2), estimated_savings_mib=round(trimmable * 0.5 / MIB, 2))


def asset_override(folder, root):
    if not root:
        return None
    work = job_dir(folder)
    try:
        with open(os.path.join(work, "slim.json"), encoding="utf-8") as f:
            state = json.load(f)
        name = state["directory"]
        if os.path.realpath(state["root"]) == os.path.realpath(root) and re.fullmatch(r"slim-[a-z0-9_]+", name):
            path = os.path.join(work, name)
            if (not linked(path) and os.path.isdir(path) and
                    os.path.dirname(os.path.realpath(path)) == os.path.realpath(work)):
                return path
    except (OSError, KeyError, TypeError, ValueError):
        pass
    return None


def cmd_slim_assets(args):
    args, size = take(args, "--max-size")
    if len(args) != 1 or size not in ("256", "512", "1024"):
        raise Failure("usage", "usage: slim-assets <folder> --max-size 256|512|1024")
    folder = args[0]
    root = asset_root(folder)
    work = os.path.abspath(job_dir(folder))
    if os.path.realpath(work) == root or os.path.realpath(work).startswith(root + os.sep):
        raise Failure("usage", "Choose a work folder outside RomFS.")
    os.makedirs(work, exist_ok=True)
    old = asset_override(folder, root)
    out = tempfile.mkdtemp(prefix="slim-", dir=work)
    marker = os.path.join(work, "slim.json")
    argv = [sys.executable, "-I", "-X", "utf8", "-u",
            os.path.join(REPO, "tools", "host", "o2n_bntx_trim.py"), "trim-dir", root,
            "--out", out, "--max-size", size, "--verify"]
    for token in ASSET_PROTECTED:
        argv.extend(["--exclude-glob", "*" + token + "*"])
    emit("progress", task="slim-assets", done=0, total=1, text="Trimming and verifying textures")
    try:
        with subprocess.Popen(argv, cwd=REPO, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, encoding="utf-8", errors="replace",
                              creationflags=CREATE_NO_WINDOW) as process:
            for line in process.stdout:
                emit("log", level="info", text=redact(line.rstrip()))
            if process.wait():
                raise Failure("slim_failed", "Texture verification failed. See Activity for details.")
        files = {rel: [file_stamp(os.path.join(root, rel)), file_stamp(os.path.join(out, rel))]
                 for rel, _ in asset_files(out)}
        saved = sum(src[0] - dst[0] for src, dst in files.values())
        # Publish the verified generation in one rename. A failed run keeps the previous tree.
        with open(out + ".json", "w", encoding="utf-8") as f:
            json.dump(dict(root=os.path.realpath(root), directory=os.path.basename(out), max_size=int(size), files=files), f)
        os.replace(out + ".json", marker)
    except BaseException:
        shutil.rmtree(out, ignore_errors=True)
        with contextlib.suppress(OSError):
            os.unlink(out + ".json")
        raise
    if old:
        shutil.rmtree(old, ignore_errors=True)
    emit("progress", task="slim-assets", done=1, total=1, text="Verified textures")
    return dict(override=out, max_size=int(size), count=len(files), saved_mib=round(saved / MIB, 2))


def push_asset_image(sd, card, profile, folder, flags, stamp):
    work = job_dir(folder)
    if isinstance(stamp, list) and len(stamp) == 2:
        root, generation = stamp
    elif isinstance(stamp, dict) and "root" in stamp:
        root = stamp["root"]
        active = asset_override(folder, root)
        if romfs_source_stamp(root, active) != stamp:
            raise Failure("slim_changed", "RomFS changed. Retry the copy.")
        if not active:
            result = sd.cmd_push_romfs(card, [profile, *flags], work_dir=work)
            return romfs_copy_layout(sd, card, folder, result)
        generation = os.path.basename(active)
    else:
        result = sd.cmd_push_romfs(card, [profile, *flags], work_dir=work)
        return romfs_copy_layout(sd, card, folder, result)
    if "--loose-romfs" in flags:
        raise Failure("usage", "Choose packed RomFS to include the verified texture overrides.")
    overlay = asset_override(folder, root)
    if not overlay or os.path.basename(overlay) != generation:
        raise Failure("slim_changed", "Texture overrides changed. Retry the copy.")
    # A new dump may have been extracted over the same directory since verification.
    with open(os.path.join(work, "slim.json"), encoding="utf-8") as f:
        state = json.load(f)
    actual = {rel: [file_stamp(os.path.join(root, rel)), file_stamp(os.path.join(overlay, rel))]
              for rel, _ in asset_files(overlay)}
    if state.get("directory") != generation or state.get("files") != actual:
        raise Failure("slim_changed", "Textures changed after verification. Run Auto-slim again.")
    # sdftp owns the transfer and manifest publish. Scope the extra packed_image
    # argument to this one engine command, including on transfer failure.
    pack = sd.o2n_romfs_pack
    original = pack.packed_image

    def packed(source, out, **kwargs):
        if os.path.realpath(source) != os.path.realpath(root):
            raise Failure("wrong_dump", "Texture overrides belong to a different dump.")
        return original(source, out, overrides=[overlay, *kwargs.pop("overrides", ())], **kwargs)

    pack.packed_image = packed
    try:
        return romfs_copy_layout(sd, card, folder,
                                 sd.cmd_push_romfs(card, [profile, "--pack-romfs"], work_dir=work))
    finally:
        pack.packed_image = original


def movie_encoder_args(encoder):
    if encoder not in ("auto", "nvenc", "qsv", "amf", "off"):
        raise Failure("usage", "Unknown movie encoder.")
    return ["--hwaccel", encoder]


def movie_program(name):
    """ffmpeg or ffprobe, as tools/host/o2n_movies.py takes it: external/bin's,
    else the system's."""
    return own_tool(name) or which_any(name)


def ffmpeg_check():
    """Return (ffmpeg, ffprobe, error) after checking VP9 support."""
    ffmpeg, ffprobe = movie_program("ffmpeg"), movie_program("ffprobe")
    if not ffmpeg or not ffprobe:
        return None, None, "not found" if not ffmpeg else "ffprobe not found"
    try:
        r = subprocess.run([ffmpeg, "-hide_banner", "-encoders"], capture_output=True, text=True,
                           errors="replace", timeout=20)
    except (OSError, subprocess.SubprocessError) as e:
        return None, None, "%s does not run (%s)" % (ffmpeg, e)
    if r.returncode or "libvpx-vp9" not in r.stdout:
        return None, None, "%s has no libvpx-vp9 encoder" % ffmpeg
    return ffmpeg, ffprobe, None


def movie_target(folder):
    """Where the movie pack goes: packs/<folder>/movies.pack of the output
    folder, else the game's movie work folder."""
    pack = profile_mod().pack_path(folder, work_version(folder))
    if pack:
        return os.path.join(os.path.dirname(pack), "movies.pack")
    return os.path.join(job_dir(folder), "movies", "movies.pack")


def astc_check():
    """(o2n-astc's path, None), or (None, why)."""
    exe = os.environ.get("O2N_ASTC") or os.path.join(
        REPO, "external", "bin", "o2n-astc" + (".exe" if os.name == "nt" else ""))
    if not os.path.isfile(exe):
        return None, "not found"
    return exe, None


def pictures_tool():
    return os.environ.get("O2N_PICTURES") or os.path.join(REPO, "tools", "host",
                                                          "o2n_pictures.py")


def pictures_made(info):
    return profile_mod().pictures_made(info["pictures"])


def pictures_key(info):
    """What the menu pictures were made of: the dump's RomFS, the profile's
    patterns and how the tool made them (pictures_made). Kept next to the
    pack (.json)."""
    want = info["pictures"]
    return {"romfs": tree_stamp(dump_paths(info)[1])[:2], "files": want["files"],
            "table": want["table"], "made": pictures_made(info)}


def pictures_record(pack):
    """The record next to a picture pack: {"key", "pictures"}. One without
    "made" is of the first version (it has the tool's checksums instead)."""
    with open(pack + ".json") as f:
        made = json.load(f)
    made["key"].pop("tool", None)
    made["key"].setdefault("made", 1)
    return made


def pictures_outdated(info):
    """Whether an older version of the tool made the menu pictures chosen,
    otherwise than this one: a title must not take them. Needs no dump."""
    pack = os.path.expanduser(info["local"].get("pictures") or "")
    if not info.get("pictures") or not os.path.isfile(pack):
        return False
    try:
        return pictures_record(pack)["key"]["made"] != pictures_made(info)
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return False


def pictures_state(info):
    """The smaller menu pictures of a game whose profile has them, for state's
    movies: {"status", "text"}, status complete, missing, incomplete (made of
    another dump) or no_file; None for a game without. A pack without a
    record was chosen by hand and is taken as it is."""
    if not info.get("pictures"):
        return None
    pack = os.path.expanduser(info["local"].get("pictures") or "")
    if not pack:
        return {"status": "missing", "text": "Menu pictures not made yet"}
    if not os.path.isfile(pack):
        return {"status": "no_file",
                "text": "%s not found. Connect its drive, then refresh" % pack}
    try:
        made = pictures_record(pack)
        if pictures_outdated(info):
            return {"status": "incomplete", "text": "Menu pictures made by an older version"}
        if made["key"] != pictures_key(info):
            return {"status": "incomplete", "text": "Menu pictures made from other game files"}
        return {"status": "complete", "text": "%d menu pictures" % made["pictures"]}
    except FileNotFoundError:
        return {"status": "complete", "text": "Menu pictures ready"}
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return {"status": "incomplete", "text": "Menu pictures not made yet"}


def make_pictures(folder, info):
    """The game's menu pictures at the console's picture size
    (tools/host/o2n_pictures.py), chosen as its `pictures`. Returns how many
    there are."""
    astc, why = astc_check()
    if why:
        raise Failure("no_astc", "Picture converter: %s" % why, fix_for("astc"))
    romfs = dump_paths(info)[1]
    out = os.path.join(os.path.dirname(movie_target(folder)), "pictures.pack")
    work = os.path.join(job_dir(folder), "movies")
    os.makedirs(work, exist_ok=True)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    want, key = info["pictures"], pictures_key(info)
    # Each job holds a picture's texels a few times over; o2n-astc itself
    # runs on every core.
    argv = [sys.executable, "-I", "-X", "utf8", "-u", pictures_tool(), "--astc", astc,
            "--jobs", str(max(1, min(4, (os.cpu_count() or 2) // 4))), "--pack", out]
    for g in want["files"]:
        argv += ["--files", g]
    argv += (["--table", want["table"]] if want["table"] else []) + [romfs, work]
    emit("progress", task="movies", done=0, total=0, unit="pictures", text="Menu pictures")
    p = subprocess.Popen(argv, cwd=REPO, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace")
    last, count, start = None, 0, time.time()
    for line in p.stdout:
        line = redact(line.rstrip())
        if not line:
            continue
        emit("log", level="info", text=line)
        last = line
        m = re.match(r"\[(\d+)/(\d+)\] .*?: (?:(\d+) pictures)?", line)
        if m:
            done, total = int(m.group(1)), int(m.group(2))
            count += int(m.group(3) or 0)
            extra = {}
            if done >= 8:
                eta = int((time.time() - start) / done * (total - done))
                extra = {"eta": eta, "left": time_left_text(eta)}
            emit("progress", task="movies", done=done, total=total, unit="files",
                 text="Menu pictures", **extra)
    if p.wait() or not os.path.isfile(out):
        raise Failure("movies_failed", "The menu pictures failed: %s" % (
            last or "exit %d" % p.returncode), "See Activity for details")
    with open(out + ".json.tmp", "w") as f:
        json.dump({"key": key, "pictures": count}, f)
    replace_file(out + ".json.tmp", out + ".json")
    choose_pack(folder, "pictures", out)
    return count


def cmd_movies(args):
    """The movie step: the game's movies (make_movies), then its smaller menu
    pictures where its profile has them (make_pictures). What is there and
    complete already is not made again when the other is not."""
    args, encoder = take(args, "--hwaccel")
    if len(args) != 1:
        raise Failure("usage", "usage: movies <folder> [--hwaccel auto|nvenc|qsv|amf|off]")
    folder = args[0]
    encode_args = [folder] + (["--hwaccel", encoder] if encoder is not None else [])
    profile_dir(folder)
    pin_version(folder)
    info = game_info(folder)
    pics = pictures_state(info) if dump_check(info)[0] else None
    if not pics:
        return encode_movies(encode_args)
    half = movies_only_state(info, folder)["status"] in ("complete", "not_needed")
    whole = half and pics["status"] == "complete"
    out = encode_movies(encode_args) if whole or not half else {}
    out["pictures"] = make_pictures(folder, info) if whole or pics["status"] != "complete" else 0
    return out


def encode_movies(args):
    """Re-encodes the game's movies above the selected limits with
    tools/host/o2n_movies.py into a movie pack, chosen as the game's
    movie_pack. The options it was made with go next to it (.json)."""
    args, encoder = take(args, "--hwaccel")
    if encoder is None:
        encoder = os.environ.get("O2N_MOVIE_HWACCEL", "auto")
    if len(args) != 1:
        raise Failure("usage", "usage: movies <folder> [--hwaccel auto|nvenc|qsv|amf|off]")
    encoder_args = movie_encoder_args(encoder)
    folder = args[0]
    profile_dir(folder)
    pin_version(folder)
    info = game_info(folder)
    ok, detail = dump_check(info)
    if not ok:
        raise Failure("no_dump", detail, "Choose the dump first.")
    if info["loads_modules"] and not have_modules(info):
        # Movies in an archive are found through the modules' file tables.
        raise Failure("no_modules", "The game's modules are not fetched yet.",
                      "Fetch them first (step 3).")
    ffmpeg, ffprobe, why = ffmpeg_check()
    if why:
        raise Failure("no_ffmpeg", "ffmpeg with VP9: %s." % why, fix_for("ffmpeg"))
    check_output()
    _exefs, romfs, _mods = dump_paths(info)
    work = os.path.join(job_dir(folder), "movies")
    out = movie_target(folder)
    os.makedirs(work, exist_ok=True)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    # The choice in local.ini (checked when the profile was read); the
    # bitrate cap follows the size and frame rate (o2n_movies.py AUTO_KBPS).
    made = movie_options(info.get("local", {}))
    opts = ["--max", made["size"], "--speed", str(movie_speed())]
    if made["fps"] != "original":
        opts += ["--fps", made["fps"]]
    tool = movies_tool()
    opts += encoder_args
    jobs, threads = movie_parallelism()
    # -u: its lines as they come (the progress), not when it ends.
    argv = [sys.executable, "-I", "-X", "utf8", "-u", tool, "--jobs", str(jobs),
            "--threads", str(threads)] + opts + \
        ["--pack", out, romfs, work]
    # Removed when the run ends well; a stop leaves it (movies_unfinished).
    run_mark = os.path.join(work, MOVIES_RUN_NAME)
    try:
        with open(run_mark + ".tmp", "w") as f:
            json.dump(movies_run_key(info), f)
        os.replace(run_mark + ".tmp", run_mark)
    except OSError as e:
        # The marker only controls the Continue label, not the encoder cache.
        emit("log", level="warn", text=redact(str(e)))
        run_mark = None
    total, done, first, fatal, found = 0, 0, None, None, None
    structured = False
    emit("progress", task="movies", phase="scanning", done=0, total=0,
         unit="files", unit_key="files", text="Looking for movies")
    p = subprocess.Popen(argv, cwd=REPO, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, encoding="utf-8", errors="replace",
                         creationflags=CREATE_NO_WINDOW,
                         env=dict(os.environ, O2N_FFMPEG=ffmpeg, O2N_FFPROBE=ffprobe, O2N_MOVIE_HWACCEL=encoder))
    for line in p.stdout:
        line = redact(line.rstrip())
        if not line:
            continue
        if movie_progress_line(line):
            structured = True
            continue
        detail = line.removeprefix("o2n_movies: ")
        from_movies = detail != line
        warning = from_movies and (detail.startswith("warning: ") or
                                   ": a CRA archive and no module holds its file table" in detail)
        emit("log", level="warn" if warning else "info", text=line)
        m = re.match(r"o2n_movies: (\d+) WebM movies, (\d+) larger", line)
        if m:
            found, total = int(m.group(1)), int(m.group(2))
        extra = {}
        if line.startswith("  encoded "):
            done += 1
            secs = re.search(r", about (\d+) s left$", line)
            if secs:
                extra = {"eta_sec": int(secs.group(1)), "eta": int(secs.group(1)), "left": time_left_text(int(secs.group(1)))}
        if from_movies and not warning and not m and " range(s), " not in detail:
            if detail.startswith("error: "):
                fatal = fatal or detail[len("error: "):]
            elif first is None:
                first = detail
        if not structured:
            emit("progress", task="movies", done=done, total=total, unit="movies", unit_key="movies",
                 phase="encoding" if total else "scanning",
                 text="Re-encoding" if total else "Looking for movies", **extra)
    rc = p.wait()
    if rc:
        raise Failure("movies_failed", "Re-encoding stopped: %s" % (fatal or first or "exit %d" % rc),
                      "The Activity page has its output.")
    if run_mark and (os.path.isfile(out) or not total):
        os.remove(run_mark)
    if not total:
        # Nothing to re-encode with these options: the app's own older pack
        # goes too (the next copy takes it off the card), so the game plays
        # its own movies. A pack chosen by hand stays.
        if os.path.abspath(os.path.expanduser(version_local(folder)["movie_pack"] or "")) == \
                os.path.abspath(out):
            for f in (out, out + ".json"):
                if os.path.isfile(f):
                    os.remove(f)
            choose_pack(folder, "movie_pack", "")
        if run_mark:
            save_movies_check(folder, game_info(folder),
                              {"movies": found, "wanted": 0, "missing": [], "stale": []})
        return dict(made, count=0, movies=found, pack=None)
    if not os.path.isfile(out):
        raise Failure("movies_failed", "The re-encode ended without %s." % out,
                      "The Activity page has its output.")
    with open(out + ".json.tmp", "w") as f:
        json.dump(made, f)
    os.replace(out + ".json.tmp", out + ".json")
    choose_pack(folder, "movie_pack", out)
    # What it re-encoded is all that needs it (the same rule as the check).
    save_movies_check(folder, game_info(folder),
                      {"movies": found, "wanted": total, "missing": [], "stale": []})
    return dict(made, count=total, movies=found, pack=out)


def movie_options(keys=None):
    """The movie re-encode's size and frame rate: local.ini's choice, else
    the defaults."""
    keys = keys or {}
    pm = profile_mod()
    return {"size": keys.get("movie_size") or pm.MOVIE_DEFAULTS["movie_size"],
            "fps": keys.get("movie_fps") or pm.MOVIE_DEFAULTS["movie_fps"]}


MOVIES_CHECK_NAME = "check.json"  # in the game's movie work folder
# A re-encode that has not ended (stopped, failed, or the app closed): its
# finished movies are kept, so the next run goes on from them.
MOVIES_RUN_NAME = "run.json"


def movies_run_key(info):
    """What a re-encode's kept movies hold for: the dump's RomFS and the
    options."""
    return {"romfs": dump_paths(info)[1], "options": movie_options(info.get("local", {}))}


def movies_unfinished(folder, info):
    """Whether a re-encode of this dump with these options started and did
    not end: the front end offers to continue it."""
    try:
        with open(os.path.join(job_dir(folder), "movies", MOVIES_RUN_NAME)) as f:
            return json.load(f) == movies_run_key(info)
    except (OSError, ValueError):
        return False


def movies_tool():
    return os.environ.get("O2N_MOVIES") or os.path.join(REPO, "tools", "host", "o2n_movies.py")


def movies_check_path(folder):
    return os.path.join(job_dir(folder), "movies", MOVIES_CHECK_NAME)


def movies_check_key(info):
    """What a movie check's answer holds for: the chosen pack (path, size
    and date), the dump and its modules, the options and the tool."""
    pack = os.path.expanduser(info["local"].get("movie_pack") or "")
    pack = os.path.abspath(pack) if pack else ""
    romfs = dump_paths(info)[1]
    cra = os.path.join(REPO, "tools", "shaders", "o2n_cra.py")
    key = {"pack": pack, "pack_file": file_stamp(pack) if pack else None,
           "romfs": romfs, "romfs_files": tree_stamp(romfs), "dump": dump_stamp(info),
           "options": movie_options(info.get("local", {})), "tool": [file_sum(movies_tool()), file_sum(cra)]}
    # Only with DLC on, so answers from before DLC stay. The check counts
    # the movies of the DLC that are on.
    dlc = dlc_built(dlc_scan(info)[1], on_only=True)
    if dlc:
        key["dlc"] = dlc
    return key


_trees = {}  # tree_stamp's answers: {folder: (when, answer)}


def tree_stamp(top):
    """A folder's file count, total size and newest date: a RomFS put back
    or extracted again at the same place is checked again. One look answers
    for a few seconds: state asks for the same folder more than once."""
    kept = _trees.get(top)
    if kept and time.monotonic() - kept[0] < 5:
        return kept[1]
    n = size = newest = 0
    for d, _, files in os.walk(top):
        for name in files:
            try:
                st = os.stat(os.path.join(d, name))
            except OSError:
                continue
            n, size, newest = n + 1, size + st.st_size, max(newest, int(st.st_mtime))
    _trees[top] = (time.monotonic(), [n, size, newest])
    return [n, size, newest]


def save_movies_check(folder, info, result):
    path = movies_check_path(folder)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + ".tmp", "w") as f:
        json.dump({"key": movies_check_key(info), "result": result}, f)
    replace_file(path + ".tmp", path)


def movies_state(info, folder):
    """The movie step, for state: the movie pack (movies_only_state) and, for
    a game with smaller menu pictures, those too ("pictures": pictures_state,
    "movies_status": the movie pack's own). The step is as complete as the
    less complete of the two; the text says what is left, else both."""
    out = movies_only_state(info, folder)
    pics = pictures_state(info) if dump_check(info)[0] else None
    if not pics:
        return out
    out["pictures"] = pics
    movies = out["movies_status"] = out["status"]
    if movies in ("no_file", "unknown"):
        return out
    if pics["status"] == "no_file":
        out["status"], out["text"] = "no_file", pics["text"]
        return out
    if pics["status"] != "complete" and movies in ("complete", "not_needed"):
        out["status"] = "missing" if not info["local"].get("movie_pack") else "incomplete"
    elif movies == "not_needed":
        out["status"] = "complete"
    left = [t for t, ok in ((out["text"], movies in ("complete", "not_needed")),
                            (pics["text"], pics["status"] == "complete")) if not ok]
    if left:
        out["text"] = ". ".join(left)
    else:
        out["text"] = pics["text"] if movies == "not_needed" else \
            "%s. %s" % (out["text"], pics["text"])
    return out


def movies_only_state(info, folder):
    """The movie pack: {"status", "text", "wanted", "missing"}.
    status: complete, incomplete (it lacks movies, or was made for another
    dump), missing (movies need re-encoding and no pack is chosen),
    not_needed (no movie needs it), no_file (the chosen pack is not there),
    unknown (not checked for this pack and dump: movies-check; "check" is
    a short id of what a check would hold for)."""
    pack = os.path.expanduser(info["local"].get("movie_pack") or "")
    if pack and not os.path.isfile(pack):
        return {"status": "no_file", "wanted": None, "missing": None,
                "text": "%s not found. Connect its drive, then refresh" % pack}
    result, key = None, None
    if dump_check(info)[0]:
        key = movies_check_key(info)
        try:
            with open(movies_check_path(folder)) as f:
                kept = json.load(f)
            if isinstance(kept, dict) and kept.get("key") == key:
                result = kept.get("result")
        except (OSError, ValueError):
            pass
    if not isinstance(result, dict):
        # "check": what a check would hold for, in short: a front end checks
        # again when it changes (another pack file, dump, RomFS or tool).
        return {"status": "unknown", "wanted": None, "missing": None, "text": "",
                "check": hashlib.sha1(json.dumps(key, sort_keys=True).encode()).hexdigest()[:16]
                if key else ""}
    try:
        wanted = int(result.get("wanted") or 0)
        lack = len(result.get("missing") or []) + len(result.get("stale") or [])
    except (TypeError, ValueError):
        return {"status": "unknown", "wanted": None, "missing": None, "text": ""}
    out = movies_answer(info, pack, wanted, lack)
    # The DLC's movies: the movie pack holds the game's alone.
    dlc = result.get("dlc_wanted")
    if isinstance(dlc, int) and dlc > 0:
        out["dlc_wanted"] = dlc
        out["dlc_text"] = "%d DLC movie%s need%s re-encoding, not supported yet" % (
            dlc, "" if dlc == 1 else "s", "s" if dlc == 1 else "")
    return out


def movies_answer(info, pack, wanted, lack):
    """movies_state's answer from a check: wanted movies need re-encoding,
    lack of them are not in the pack."""
    if wanted == 0:
        return {"status": "not_needed", "wanted": 0, "missing": 0,
                "text": "No movie needs re-encoding"}
    if not pack:
        return {"status": "missing", "wanted": wanted, "missing": wanted,
                "text": "%d movie%s need%s re-encoding" % (
                    wanted, "" if wanted == 1 else "s", "s" if wanted == 1 else "")}
    if lack:
        return {"status": "incomplete", "wanted": wanted, "missing": lack,
                "text": "%d of %d movies missing from the pack" % (lack, wanted)}
    # The check sees where the movies are, not how they were made: the
    # app's record beside the pack says that (an older app's 960x540, or
    # Original fps). A pack without a record is taken as it is.
    made = info.get("movie_pack_made")
    want = movie_options(info.get("local", {}))
    if made and made != want:
        return {"status": "incomplete", "wanted": wanted, "missing": 0,
                "text": "Made at %s, %s instead of %s at %s" % (
                    made["size"], "original frame rates" if made["fps"] == "original" else
                    made["fps"] + " fps", want["size"],
                    "original frame rates" if want["fps"] == "original" else want["fps"] + " fps")}
    return {"status": "complete", "wanted": wanted, "missing": 0,
            "text": "%d movie%s re-encoded" % (wanted, "" if wanted == 1 else "s")}


def cmd_movies_check(args):
    """Checks the chosen movie pack against the dump: every movie larger
    than 1280x720 or faster than 30 fps must be in it (o2n_movies.py
    --check); with no pack, how many need it (--list). The answer is kept
    until the pack, the dump or the tool changes."""
    if len(args) != 1:
        raise Failure("usage", "usage: movies-check <folder>")
    folder = args[0]
    profile_dir(folder)
    pin_version(folder)
    info = game_info(folder)
    ok, detail = dump_check(info)
    if not ok:
        raise Failure("no_dump", detail, "Choose the game files first")
    if info["loads_modules"] and not have_modules(info):
        raise Failure("no_modules", "The modules are missing",
                      "Fetch the modules first")
    if not movie_program("ffprobe"):
        raise Failure("no_ffmpeg", "ffprobe not found", fix_for("ffmpeg"))
    pack = os.path.expanduser(info["local"].get("movie_pack") or "")
    if pack and not os.path.isfile(pack):
        return movies_state(info, folder)
    _exefs, romfs, _mods = dump_paths(info)
    work = os.path.join(job_dir(folder), "movies", "check")
    os.makedirs(work, exist_ok=True)
    made = movie_options(info.get("local", {}))
    argv = [sys.executable, "-I", "-X", "utf8", "-u", movies_tool(), "--max", made["size"],
            "--fps", made["fps"]] + (["--check", pack] if pack else ["--list"]) + [romfs, work]
    emit("progress", task="movies-check", done=0, total=0, unit="movies",
         text="Checking the movies")
    r = subprocess.run(argv, cwd=REPO, stdin=subprocess.DEVNULL, capture_output=True,
                       text=True, encoding="utf-8", errors="replace")
    result, first = None, None
    for line in (r.stdout + "\n" + r.stderr).splitlines():
        if line.strip():
            emit("log", level="info", text=redact(line.rstrip()))
        if line.startswith("o2n_movies: check: "):
            try:
                result = json.loads(line[len("o2n_movies: check: "):])
            except ValueError:
                pass
        m = re.match(r"o2n_movies: (\d+) WebM movies, (\d+) larger", line)
        if m and not pack:
            result = {"movies": int(m.group(1)), "wanted": int(m.group(2)), "missing": [],
                      "stale": []}
        if first is None and line.startswith("o2n_movies: ") and not m and \
                not line.startswith("o2n_movies: check: "):
            first = line[len("o2n_movies: "):]
    if r.returncode or result is None:
        raise Failure("movies_failed", "The movie check failed: %s" % redact(
            first or "exit %d" % r.returncode), "See Activity for details")
    # The DLC that are on: how many of their movies need re-encoding (the
    # movie pack does not cover them; None when one could not be read).
    dlc = [d for d in dlc_scan(info)[1] if d["on"] and d["kind"] == "content"]
    if dlc:
        result["dlc_wanted"] = 0
    for d in dlc:
        dwork = os.path.join(job_dir(folder), "movies", "check-dlc-%d" % d["index"])
        os.makedirs(dwork, exist_ok=True)
        r = subprocess.run([sys.executable, "-I", "-X", "utf8", "-u", movies_tool(),
                            "--max", made["size"], "--fps", made["fps"], "--list", d["romfs"],
                            dwork], cwd=REPO,
                           stdin=subprocess.DEVNULL, capture_output=True, text=True,
                           encoding="utf-8", errors="replace")
        m = re.search(r"^o2n_movies: \d+ WebM movies, (\d+) larger", r.stdout, re.M)
        if r.returncode or not m:
            emit("log", level="warn", text="DLC %d: its movies could not be checked" %
                 d["index"])
            result["dlc_wanted"] = None
            break
        result["dlc_wanted"] += int(m.group(1))
    save_movies_check(folder, info, result)
    return movies_state(info, folder)


def movie_pack_made(pack):
    """The options a movie pack was made with (the app's .json), or None."""
    try:
        with open(pack + ".json") as f:
            d = json.load(f)
        return {"size": str(d["size"]), "fps": str(d["fps"])}
    except (OSError, ValueError, KeyError, TypeError):
        return None


# --- NUP containers -----------------------------------------------------

ZSTD_PROBE = """try:
    from compression import zstd
except ImportError:
    from backports import zstd
"""

# What to do about each error of tools/host/o2n_nup.py.
NUP_FIX = {
    "bad_nup": "The file is damaged or not a NUP: copy it again.",
    "unsupported_codec": "Update Ounce2NX or repack the NUP using raw, zstd or LZ4B without codec flags.",
    "no_zstd": "Use Python 3.14 or newer, or install backports.zstd in the extractor's Python.",
    "no_file": "Choose the NUP file again.",
    "no_room": "Free room on that drive, or extract to another folder.",
    "exists": "Extract to another folder.",
    "no_write": "Extract to another folder.",
    "no_package": "Choose a NUP of the update the profile is made for.",
    "other_game": "Choose this game's NUP.",
    "several_programs": "Extract it with tools/host/o2n_nup.py --title-id (docs/usage.md).",
    "no_code": "Choose a NUP with the game's code.",
    "no_romfs": "Choose a NUP with the game's data.",
}


def nup_python(need_zstd=True):
    """A Python that reads zstd, as tools/host/o2n_nup.py needs: this one,
    else the shader extractor's (backports.zstd); else None (or this one
    when zstd is not needed)."""
    try:
        exec(compile(ZSTD_PROBE, "probe", "exec"), {})
        return sys.executable
    except Exception:
        pass
    py = shader_python()
    if py != sys.executable and os.path.isfile(py):
        try:
            if subprocess.run([py, "-I", "-c", ZSTD_PROBE], capture_output=True,
                              stdin=subprocess.DEVNULL, timeout=60).returncode == 0:
                return py
        except (OSError, subprocess.SubprocessError):
            pass
    return None if need_zstd else sys.executable


def nup_tool(argv, progress=None, need_zstd=False):
    """tools/host/o2n_nup.py's JSON result; its error as a Failure."""
    py = nup_python(need_zstd)
    if py is None:
        raise Failure("no_zstd", "Python's zstd module is missing", NUP_FIX["no_zstd"])
    tool = os.environ.get("O2N_NUP") or os.path.join(OWN_REPO, "tools", "host", "o2n_nup.py")
    result, error = None, None
    with subprocess.Popen([py, "-I", "-X", "utf8", "-u", tool] + argv + ["--json"], cwd=REPO,
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True, encoding="utf-8",
                          errors="replace") as p:
        for line in p.stdout:
            line = line.rstrip()
            m = re.match(r"o2n_nup: progress (\d+) (\d+)$", line)
            if m:
                if progress:
                    progress(int(m.group(1)), int(m.group(2)))
                continue
            if line.startswith("{"):
                try:
                    result = json.loads(line)
                    continue
                except ValueError:
                    pass
            if line:
                m = re.match(r"o2n_nup: error: (\w+): (.*)", line)
                if m:
                    error = (m.group(1), m.group(2))  # the failure says it (once)
                    continue
                emit("log", level="info", text=redact(line))
    rc = p.returncode
    if rc or result is None:
        code, text = error or ("nup_failed", "o2n_nup.py ended with exit %d" % rc)
        raise Failure(code, text[:1].upper() + text[1:] + ".",
                      NUP_FIX.get(code, "See Activity for details"))
    return result


def cmd_nup_info(args):
    """What a NUP container holds (o2n_nup.py info)."""
    if len(args) != 1:
        raise Failure("usage", "usage: nup-info <file.nup>")
    return nup_tool(["info", os.path.abspath(os.path.expanduser(args[0]))], need_zstd=False)


def nup_folder_name(nup):
    """The folder a NUP is written to: the file's name without .nup (a
    file without that suffix gets " (extracted)", not its own name)."""
    name = os.path.basename(nup)
    if name.lower().endswith(".nup") and len(name) > 4:
        return name[:-4]
    return name + " (extracted)"


def cmd_nup(args):
    """Writes the update the profile is made for out of a NUP container as a
    dump folder (o2n_nup.py extract): <parent>/<name>/updates/<version>/exefs
    and romfs, <name> the file's name without .nup, <parent> by default the
    file's folder. The
    code is checked against the profile's module_id lines before the RomFS
    is written. The new exefs folder becomes the game's dump.
    A NUP without that update whose base game is it by those lines (a dump
    with the update in it, packed as the base game) is written as the update."""
    if len(args) not in (2, 3):
        raise Failure("usage", "usage: nup <folder> <file.nup> [<parent folder>]")
    folder = args[0]
    info = game_info(folder)
    nup = os.path.abspath(os.path.expanduser(args[1]))
    if os.path.isdir(nup):
        raise Failure("no_file", "%s is a folder, not a NUP file." % nup, NUP_FIX["no_file"])
    if not os.path.isfile(nup):
        raise Failure("no_file", "%s is not there." % nup, NUP_FIX["no_file"])
    parent = os.path.abspath(os.path.expanduser(args[2])) if len(args) == 3 else \
        os.path.dirname(nup)
    out = os.path.join(parent, nup_folder_name(nup))
    pm = profile_mod()
    emit("progress", task="nup", done=0, total=0, unit="bytes", text="Reading the NUP")
    # Each version the profile is made for that the NUP holds, and its bytes.
    held = {}
    for p in nup_tool(["info", nup], need_zstd=False)["packages"]:
        if p["kind"] in ("base", "update") and not p["empty"]:
            v = 0 if p["kind"] == "base" else p["version"]
            held[v] = held.get(v, 0) + max(1, p["bytes"])
    weight = {v: n for v, n in held.items() if v in info["versions"]}
    merged = None  # the update the base game is
    if not weight and 0 in held and info["versions"]:
        code = nup_tool(["code", nup])
        merged = version_of_code(
            info, lambda mod: bytes.fromhex(code["modules"].get(mod, "")), code["nros"])
        if merged is not None:
            weight[merged] = held[0]
            emit("log", level="info", text="The base game in this NUP is %s" %
                 version_name(merged, info))
    vers = sorted(weight)
    if not vers and info["several_versions"]:
        names = [version_name(v, info) for v in sorted(held)]
        names = ", ".join(names[:-1]) + " and " + names[-1] if len(names) > 1 else \
            "".join(names) or "no game"
        raise Failure("no_package", "This NUP holds %s, but %s is needed" % (
            names, made_for(info)), "Choose a NUP of %s" % made_for(info))
    if not vers:
        vers = [info["version"]]  # the tool says what the NUP holds
    made = {}  # version: the package folder this run made (removed on a wrong update)
    new_out = not os.path.lexists(out)  # then all of it is this run's

    def sel(v):
        if merged is not None:
            return ["--version", "0", "--as-version", str(v)]
        return ["--version", str(v)] if v is not None else []

    def refuse_wrong(r, v):
        try:
            bad = pm.dump_mismatch(profile_dir(folder), r["exefs"],
                                   v if info["several_versions"] else None)
        except pm.ProfileError as e:
            raise Failure("bad_profile", str(e))
        if bad:
            if new_out:
                shutil.rmtree(out, ignore_errors=True)
            else:
                for m in made.values():
                    shutil.rmtree(m, ignore_errors=True)
                    try:
                        os.rmdir(os.path.dirname(m))  # updates/, when empty
                    except OSError:
                        pass
            raise Failure("wrong_update", "%s Its %s is another build." %
                          (pm.wrong_update(v).replace("This dump", "This NUP"), bad),
                          NUP_FIX["no_package"])

    # The code of each first, so nothing large is written for another build.
    for v in vers:
        target = None if v is None else os.path.join(out, "updates", str(v)) if v else \
            os.path.join(out, "base")
        fresh = target is not None and not os.path.lexists(target)
        r = nup_tool(["extract", nup, out, "--only", "exefs"] + sel(v))
        if fresh:
            made[v] = r["folder"]
        refuse_wrong(r, v)
    total = sum(weight.values())
    before, results = 0, []
    for v in vers:
        last = v == vers[-1]

        def progress(done, whole, v=v, before=before):
            if len(vers) == 1:
                emit("progress", task="nup", done=done, total=whole, unit="bytes",
                     text="Extracting")
            else:  # each version's share of the whole
                emit("progress", task="nup", done=before + weight[v] * done // max(1, whole),
                     total=total, unit="bytes", text="Extracting")
        # The DLC once, with the last version.
        r = nup_tool(["extract", nup, out] + sel(v) + ([] if last else ["--no-dlc"]), progress)
        refuse_wrong(r, v)  # NRO modules are checked through the RomFS
        results.append(r)
        before += weight.get(v, 0)
    r = results[-1]  # the newest
    cmd_set_local([folder, "exefs=" + r["exefs"]])
    return {"exefs": r["exefs"], "root": dump_root(r["exefs"]), "folder": r["folder"],
            "bytes": sum(x["bytes"] for x in results),
            "written": sum(x["written"] for x in results),
            "versions": [nup_version(x) for x in results],
            # The DLC written beside the game (index, version, error: exists
            # or io for one that was not).
            "dlc": [{k: x.get(k) for k in ("index", "version", "error")}
                    for x in r.get("dlc") or []]}


def adopt_titles():
    """Moves the titles earlier versions of the app built in their own
    build/games to the folder all versions share (o2n_profile.default_titles),
    each with its record: the newest of a name, never over one that is there.
    One that cannot be moved stays. The names moved."""
    pm = profile_mod()
    data, to = pm.installed_in(REPO), pm.titles_dir(REPO)
    if not data or to != pm.default_titles(REPO):
        return []
    newest = {}
    for version in sorted(os.listdir(os.path.join(data, "checkouts"))):
        repo = os.path.join(data, "checkouts", version)
        games = os.path.join(repo, "build", "games")
        if not pm.installed_in(repo) or not os.path.isdir(games):
            continue
        for name in os.listdir(games):
            path = os.path.join(games, name)
            if name.endswith(".nsp") and os.path.isfile(path) and (
                    name not in newest or
                    os.path.getmtime(path) > os.path.getmtime(newest[name])):
                newest[name] = path
    moved = []
    for name, path in sorted(newest.items()):
        dest = os.path.join(to, name)
        if os.path.lexists(dest):
            continue
        try:
            os.makedirs(to, exist_ok=True)
            os.rename(path, dest)
            moved.append(name)
            if os.path.isfile(path + ".json"):
                replace_file(path + ".json", dest + ".json")
        except OSError as e:
            emit("log", level="warn", text=redact("%s stays where it is: %s" % (path, e)))
    return moved


def cmd_adopt_local(args):
    """Copies each game's local.ini from another checkout where this one has
    none (the paths of a dump and a pack stay when the checkout changes),
    and each profile it lacks that was used there (one made by new-game,
    which only that checkout has): its whole folder. The titles of the app's
    earlier versions come along (adopt_titles)."""
    if len(args) != 1:
        raise Failure("usage", "usage: adopt-local <other checkout>")
    other = os.path.abspath(os.path.expanduser(args[0]))
    if other == REPO:
        return {"copied": []}
    src_games = os.path.join(other, "games")
    if not os.path.isdir(src_games):
        raise Failure("bad_folder", "%s has no games folder" % other)
    copied = []
    for folder in sorted(os.listdir(os.path.join(REPO, "games"))):
        mine = os.path.join(REPO, "games", folder)
        theirs = os.path.join(src_games, folder, "local.ini")
        if (os.path.isfile(os.path.join(mine, "profile.ini")) and os.path.isfile(theirs) and
                not os.path.exists(os.path.join(mine, "local.ini"))):
            shutil.copyfile(theirs, os.path.join(mine, "local.ini.tmp"))
            replace_file(os.path.join(mine, "local.ini.tmp"), os.path.join(mine, "local.ini"))
            # What was copied to the card from this computer comes along.
            rec = os.path.join(src_games, folder, COPIED_NAME)
            if os.path.isfile(rec) and not os.path.exists(os.path.join(mine, COPIED_NAME)):
                shutil.copyfile(rec, os.path.join(mine, COPIED_NAME))
            copied.append(folder)
    profiles = []
    for folder in sorted(os.listdir(src_games)):
        theirs, mine = os.path.join(src_games, folder), os.path.join(REPO, "games", folder)
        if (re.fullmatch(r"[A-Za-z0-9._\-]+", folder) and not folder.startswith(".") and
                os.path.isfile(os.path.join(theirs, "profile.ini")) and
                os.path.isfile(os.path.join(theirs, "local.ini")) and not os.path.exists(mine)):
            tmp = mine + ".tmp"
            shutil.rmtree(tmp, ignore_errors=True)
            shutil.copytree(theirs, tmp)
            replace_file(tmp, mine)
            profiles.append(folder)
    return {"copied": copied, "profiles": profiles, "titles": adopt_titles()}


def cmd_setup_python(args):
    """Makes external/shader-venv for the shader extractor: a venv of this
    Python with tools/shaders/requirements.txt. A venv records its own path,
    so it is made in place; the old one comes back when this fails."""
    venv = os.path.join(REPO, "external", "shader-venv")
    req = os.path.join(REPO, "tools", "shaders", "requirements.txt")
    if not os.path.isfile(req):
        raise Failure("no_requirements", "%s is missing" % req)
    py = os.path.join(venv, "Scripts", "python.exe") if os.name == "nt" else \
        os.path.join(venv, "bin", "python3")
    old = venv + ".old"
    if os.path.isdir(old):
        shutil.rmtree(old)
    if os.path.isdir(venv):
        os.replace(venv, old)
    steps = [("venv", [sys.executable, "-m", "venv", venv],
              "Install the venv package (python3-venv on Debian and Ubuntu)"),
             ("pip", [py, "-m", "pip", "install", "--disable-pip-version-check", "--no-input",
                      "-r", req], "Check the internet connection")]
    try:
        for name, argv, fix in steps:
            emit("log", level="info", text="%s: %s" % (name, " ".join(
                os.path.basename(a) if os.path.isabs(a) else a for a in argv)))
            r = subprocess.run(argv, stdin=subprocess.DEVNULL, capture_output=True, text=True,
                               errors="replace", cwd=REPO)
            out = (r.stdout + r.stderr).splitlines()
            for line in out:
                if line.strip():
                    emit("log", level="info", text=redact(line))
            if r.returncode != 0:
                last = next((l for l in reversed(out) if l.strip()), "exit %d" % r.returncode)
                raise Failure("setup_failed", redact("%s failed: %s" % (name, last)), fix)
    except BaseException:
        shutil.rmtree(venv, ignore_errors=True)
        if os.path.isdir(old):
            os.replace(old, venv)
        raise
    shutil.rmtree(old, ignore_errors=True)
    return {"python": py}


# --- the shader pack: a job that outlives the front end -----------------
#
# 'shaders' starts 'job-run' in its own process group and returns once the
# job holds <work>/<game>/job.lock. The job keeps that lock for its whole
# life, so "running" means "the lock is held", whatever job.json says (a
# reboot leaves "running" there). Only the lock holder writes job.json while
# it runs; job-stop writes it after the job has ended.

JOB_FILE = "job.json"
JOB_LOG = "job.log"
JOB_LOCK = "job.lock"
LOG_KEEP = 20 << 20  # a longer job log is moved to job.log.1 at the next build
# Free space a game's shader work wants: about 25 GB for 130,000 shaders
# (docs/usage.md, "Shader pack").
WORK_FREE = 30 << 30


def work_root():
    """Where shader packs are built (O2N_WORK, else a per-user data folder)."""
    return profile_mod().work_root()


def work_version(folder):
    """The version whose builds are in use, for a profile of several
    versions: the chosen dump's, or the one this process is pinned to
    (pin_version); None for a profile of one version."""
    return profile_mod().chosen_version(os.path.join(games_dir(), folder))


def pin_version(folder, version=None):
    """Keeps this process and the tools it starts on `version` (default: the
    one in use now) while the choice changes, so a build's folders and its
    pack stay that version's. Returns the version (None: one version)."""
    v = work_version(folder) if version is None else version
    if v is not None:
        os.environ[profile_mod().PIN_ENV] = "%s:%d" % (folder, v)
    return v


def job_dir(folder, version=None):
    """The game's work folder; <folder>/<version> for one version of a
    profile of several (default: the one in use), except the version whose
    builds the folder held before the profile was made for several
    (root_version): its stay where they are."""
    d = os.path.join(work_root(), folder)
    v = work_version(folder) if version is None else version
    return d if v is None or v == root_version(folder) else os.path.join(d, str(v))


# A profile made for one update can later be made for several. Its work
# folder then holds that update's builds directly (<work>/<game>/build, ...)
# and its copy record names no update. Both stay that update's: the one the
# chosen dump is when this is first seen, kept in <work>/<game>/version.json
# (the other updates get <work>/<game>/<update>/), and the record's game code
# gets that update. Without this the new profile would build the pack again,
# re-encode the movies and call the copied code changed. Nothing is moved,
# so a checkout of before still finds its files.
ROOT_VERSION_FILE = "version.json"
_root_versions = {}


# What a game's work folder holds of no version's builds: the note itself,
# packed game data (sdftp.py PACKED_WORK, a folder for each version) and a
# title being made (pack-game.py packed_work).
NOT_BUILDS = (ROOT_VERSION_FILE, "packed", "title", "dump")


def root_version(folder):
    """The update whose builds the game's work folder holds directly, for a
    profile made for several that was made for one before; else None."""
    if folder in _root_versions:
        return _root_versions[folder]
    pm = profile_mod()
    d = os.path.join(games_dir(), folder)
    root = os.path.join(work_root(), folder)
    marker = os.path.join(root, ROOT_VERSION_FILE)
    v = None
    try:
        with open(marker) as f:
            v = json.load(f).get("version")
        v = v if isinstance(v, int) else None
    except (OSError, ValueError, AttributeError):
        try:
            several = pm.versions(d)
        except pm.ProfileError:
            several = []
        loose = [n for n in (os.listdir(root) if several and os.path.isdir(root) else [])
                 if not n.isdigit() and n not in NOT_BUILDS]
        if loose:
            exefs = pm.local_exefs(d)
            v = pm.matching_version(d, os.path.expanduser(exefs)) if exefs else None
            if v is None:
                return None  # no dump chosen yet: decided once there is one
            tmp = "%s.%d.tmp" % (marker, os.getpid())
            with open(tmp, "w") as f:
                json.dump({"version": v}, f)
            replace_file(tmp, marker)
    _root_versions[folder] = v
    return v


def adopt_copied(folder):
    """A copy record made while the profile was made for one update: its
    game code gets the update it was (copy_now records it since)."""
    pm = profile_mod()
    d = os.path.join(games_dir(), folder)
    try:
        if not pm.versions(d):
            return
    except pm.ProfileError:
        return
    doc = read_copied_doc(folder)
    code = doc.get("parts", {}).get("code") if isinstance(doc.get("parts"), dict) else None
    stamp = code.get("stamp") if isinstance(code, dict) else None
    if not isinstance(stamp, list) or any(isinstance(e, list) and e and e[0] == "version"
                                          for e in stamp):
        return
    v = root_version(folder)
    if v is None:
        exefs = pm.local_exefs(d)
        v = pm.matching_version(d, os.path.expanduser(exefs)) if exefs else None
    if v is not None:
        code["stamp"] = [["version", v]] + stamp
        save_copied(folder, doc["parts"], doc.get("card"))


def job_version(folder):
    """The version whose shader job to follow or stop: the one building now
    (one build at a time per game), else the one in use. None for a
    profile of one version."""
    pm = profile_mod()
    vs = pm.versions(os.path.join(games_dir(), folder))
    if not vs:
        return None
    now = work_version(folder)
    for v in [now] + [x for x in vs if x != now]:
        if job_running(folder, v):
            return v
    return now


PACK_KEYS = ("shader_pack", "movie_pack", "pictures")
# The dump a shader job builds from: the one chosen when it was started
# (the choice may change before the job reads it).
JOB_DUMP_ENV = "O2N_JOB_EXEFS"
KEPT_FILE = "packs.json"  # a version's packs while another one is chosen


def read_kept(folder, version):
    try:
        with open(os.path.join(job_dir(folder, version), KEPT_FILE)) as f:
            kept = json.load(f)
    except (OSError, ValueError):
        return {}
    return {k: str(kept.get(k) or "") for k in PACK_KEYS} if isinstance(kept, dict) else {}


def write_kept(folder, version, kept):
    d = job_dir(folder, version)
    path = os.path.join(d, KEPT_FILE)
    if not kept:
        if os.path.isfile(path):
            os.remove(path)
        return
    os.makedirs(d, exist_ok=True)
    tmp = path + ".%d.tmp" % os.getpid()
    with open(tmp, "w") as f:
        json.dump(kept, f, indent=1)
    replace_file(tmp, path)


def version_local(folder):
    """The pack keys of the version this process works for: local.ini's
    while it is the chosen one, else those kept with it (choose_pack)."""
    pm = profile_mod()
    d = profile_dir(folder)
    v = pm.chosen_version(d)
    if v is not None and v != pm.local_version(d):
        kept = read_kept(folder, v)
        return {k: kept.get(k, "") for k in PACK_KEYS}
    keys = read_keys(d)[0]
    return {k: keys.get(k, "") for k in PACK_KEYS}


def choose_pack(folder, key, value):
    """Makes `value` the game's `key` (one of PACK_KEYS) at the end of
    a build: in local.ini, or, when the version the build ran for is no
    longer the chosen one, kept with that version until it is chosen
    again."""
    pm = profile_mod()
    d = profile_dir(folder)
    v = pm.chosen_version(d)
    if v is not None and v != pm.local_version(d):
        kept = read_kept(folder, v)
        kept[key] = os.path.abspath(os.path.expanduser(value)) if value else ""
        write_kept(folder, v, {k: x for k, x in kept.items() if x})
        return
    cmd_set_local([folder, "%s=%s" % (key, value)])


def free_bytes(path):
    p = path
    while p and not os.path.exists(p):
        up = os.path.dirname(p)
        if up == p:
            break
        p = up
    try:
        return shutil.disk_usage(p).free
    except OSError:
        return None


class JobLock:
    """The exclusive lock on <dir>/job.lock (flock; on Windows a byte-range
    lock). The system drops it when its holder ends, however it ends."""

    def __init__(self, d):
        self.path = os.path.join(d, JOB_LOCK)
        self.f = None

    def acquire(self, wait=0.0):
        """Whether the lock is ours now. Tried for `wait` seconds: an engine
        that asks whether a job runs holds it for a moment."""
        end = time.monotonic() + wait
        while not self.take():
            if time.monotonic() >= end:
                return False
            time.sleep(0.003)
        return True

    def take(self):
        try:
            f = open(self.path, "a+b")
        except OSError:
            return False
        try:
            if os.name == "nt":
                import msvcrt
                f.seek(0)
                msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(f.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            f.close()
            return False
        self.f = f
        return True

    def release(self):
        if not self.f:
            return
        if os.name == "nt":
            import msvcrt
            try:
                self.f.seek(0)
                msvcrt.locking(self.f.fileno(), msvcrt.LK_UNLCK, 1)
            except OSError:
                pass
        self.f.close()
        self.f = None


def job_running(folder, version=None):
    d = job_dir(folder, version)
    if not os.path.isfile(os.path.join(d, JOB_LOCK)):
        return False
    lock = JobLock(d)
    if lock.acquire(0.02):
        lock.release()
        return False
    return True


def read_job_file(folder, version=None):
    path = os.path.join(job_dir(folder, version), JOB_FILE)
    for attempt in range(50):
        try:
            with open(path) as f:
                return json.load(f)
        except PermissionError:
            # Windows: being replaced right now (replace_file); not "no job".
            if os.name != "nt" or attempt == 49:
                return None
            time.sleep(0.02)
        except (OSError, ValueError):
            return None


def read_job(folder, version=None):
    job = read_job_file(folder, version)
    running = job_running(folder, version)
    if job is None:
        return {"state": "running"} if running else None
    if job.get("skipped") and "unsupported" not in job:
        # From an engine before 1.27, which counted both as skipped.
        job.update(count_skipped(summary_skipped(
            os.path.join(job_dir(folder, version), "extract", "summary.txt"))))
    if running:
        job["state"] = "running"
    elif job.get("state") == "running":
        job["state"] = "stopped"  # ended without saying so (a reboot, a kill)
    return job


def write_job(folder, version=None, **fields):
    d = job_dir(folder, version)
    os.makedirs(d, exist_ok=True)
    path = os.path.join(d, JOB_FILE)
    job = read_job_file(folder, version) or {}
    job.update(fields)
    tmp = path + ".%d.tmp" % os.getpid()
    with open(tmp, "w") as f:
        json.dump(job, f, indent=1)
    replace_file(tmp, path)
    return job


def tool_paths():
    """The extractor, the builder and the extractor's Python (tests swap
    them with O2N_SHEXTRACT, O2N_SHBUILD and O2N_SHADER_PYTHON)."""
    tools = os.path.join(REPO, "tools", "shaders")
    return (os.environ.get("O2N_SHEXTRACT") or os.path.join(tools, "o2n_shextract.py"),
            os.environ.get("O2N_SHBUILD") or os.path.join(tools, "o2n_shbuild.py"),
            shader_python())


def shader_python():
    """The extractor's Python: O2N_SHADER_PYTHON, else external/shader-venv
    (setup-python), else this Python when it has the extractor's packages
    (the AppImage's own Python does)."""
    if os.environ.get("O2N_SHADER_PYTHON"):
        return os.environ["O2N_SHADER_PYTHON"]
    venv = os.path.join(REPO, "external", "shader-venv")
    vpy = os.path.join(venv, "Scripts", "python.exe") if os.name == "nt" else \
        os.path.join(venv, "bin", "python3")
    if os.path.isfile(vpy):
        return vpy
    try:
        exec(compile(SHADER_PYTHON_PROBE, "probe", "exec"), {})
        return sys.executable
    except Exception:
        return vpy


def translator_has_runtime():
    """The translator in external/xlate carries the .NET runtime (a
    self-contained build, as in the prebuilt tools): no .NET needed."""
    x = os.path.join(REPO, "external", "xlate")
    return any(os.path.isfile(os.path.join(x, n))
               for n in ("libcoreclr.so", "coreclr.dll", "libcoreclr.dylib"))


def dump_paths(info):
    exefs = os.path.abspath(os.path.expanduser(info["local"].get("exefs") or ""))
    base = os.path.dirname(exefs.rstrip("/\\"))
    return exefs, os.path.join(base, "romfs"), os.path.join(base, "modules")


def is_module(name):
    """A module the runtime saved; ._<name> is macOS' own file beside one."""
    return name.endswith(".nro") and not name.startswith("._")


def file_stamp(path):
    try:
        st = os.stat(path)
    except OSError:
        return None
    return [st.st_size, st.st_mtime_ns]


HASHES_NAME = "hashes.json"  # in the work folder: {path: [size, mtime_ns, sha1]}
_hashes = None


def file_sum(path):
    """The sha1 of a file, or None when it cannot be read. Kept in the work
    folder's hashes.json by path, size and date, so a large file is read
    once, not at every state."""
    global _hashes
    path = os.path.abspath(path)
    st = file_stamp(path)
    if st is None:
        return None
    cache = os.path.join(work_root(), HASHES_NAME)

    def load():
        try:
            with open(cache) as f:
                data = json.load(f)
        except (OSError, ValueError):
            return {}
        return data if isinstance(data, dict) else {}

    if _hashes is None:
        _hashes = load()
    kept = _hashes.get(path)
    if isinstance(kept, list) and len(kept) == 3 and kept[:2] == st:
        return kept[2]
    h = hashlib.sha1()
    try:
        with open(path, "rb") as f:
            for chunk in iter(lambda: f.read(1 << 20), b""):
                h.update(chunk)
    except OSError:
        return None
    if file_stamp(path) != st:  # changed while it was read
        return None
    digest = h.hexdigest()
    _hashes[path] = st + [digest]
    # Other engines may have added theirs meanwhile; entries whose file is
    # gone or changed are dropped.
    merged = dict(load(), **_hashes)
    _hashes = {k: v for k, v in merged.items()
               if isinstance(v, list) and len(v) == 3 and file_stamp(k) == v[:2]}
    try:
        # Only into a work folder there already (not made for a cache).
        tmp = "%s.%d.tmp" % (cache, os.getpid())
        with open(tmp, "w") as f:
            json.dump(_hashes, f)
        replace_file(tmp, cache)
    except OSError:
        pass  # only a cache: read again next time
    return digest


def code_stamp(exefs, mdir):
    """What a pack is made from, by content: the dump's code and the modules
    in `mdir`, wherever they are (a moved or extracted copy is the same)."""
    mods = sorted([n, file_sum(os.path.join(mdir, n))]
                  for n in (os.listdir(mdir) if os.path.isdir(mdir) else []) if is_module(n))
    return {"main": file_sum(os.path.join(exefs, "main")),
            "npdm": file_sum(os.path.join(exefs, "main.npdm")), "modules": mods}


def dump_stamp(info):
    exefs, _, mdir = dump_paths(info)
    return code_stamp(exefs, mdir)


def place_stamp(info):
    """The record before content stamps (still written at the end of a build
    an older engine started): the dump's folder and its files' sizes and
    dates."""
    exefs, _, mdir = dump_paths(info)
    mods = sorted([n] + (file_stamp(os.path.join(mdir, n)) or [])
                  for n in (os.listdir(mdir) if os.path.isdir(mdir) else []) if is_module(n))
    return {"exefs": exefs, "main": file_stamp(os.path.join(exefs, "main")),
            "npdm": file_stamp(os.path.join(exefs, "main.npdm")), "modules": mods}


def old_stamp(stamp):
    return isinstance(stamp, dict) and "exefs" in stamp


def same_dump(stamp, info):
    """Whether something recorded with `stamp` was made from this dump and
    these modules (a record of either kind)."""
    if old_stamp(stamp):
        return stamp == place_stamp(info)
    return stamp == dump_stamp(info)


def upgrade_built_stamp(folder, info):
    """Rewrites an old record of the finished pack by content while the dump
    is still where it was, so the pack stays when the dump moves later.
    Skipped while a build holds the job folder."""
    lock = JobLock(job_dir(folder))
    if not lock.acquire():
        return
    try:
        built = (read_job_file(folder) or {}).get("built") or {}
        if old_stamp(built.get("stamp")) and same_dump(built["stamp"], info):
            write_job(folder, built=dict(built, stamp=dump_stamp(info)))
    except OSError:
        pass
    finally:
        lock.release()


def carry_modules(old, new):
    """Copies the fetched modules beside the dump at `old` to beside the dump
    at `new` when both hold the same code (a moved or extracted copy of one
    dump). It never fails its caller: modules not copied are fetched again."""
    old, new = (os.path.abspath(os.path.expanduser(p)).rstrip("/\\") for p in (old, new))
    odir = os.path.join(os.path.dirname(old), "modules")
    ndir = os.path.join(os.path.dirname(new), "modules")
    if old == new or odir == ndir or not os.path.isdir(odir):
        return
    names = sorted(n for n in os.listdir(odir) if is_module(n))
    missing = [n for n in names if not os.path.exists(os.path.join(ndir, n))]
    if not missing:
        return
    for n in ("main", "main.npdm"):
        here = file_sum(os.path.join(old, n))
        if here is None or here != file_sum(os.path.join(new, n)):
            return  # another version, or the old dump is gone
    try:
        os.makedirs(ndir, exist_ok=True)
        for n in missing:
            part = os.path.join(ndir, n + ".part")
            shutil.copyfile(os.path.join(odir, n), part)
            replace_file(part, os.path.join(ndir, n))
    except OSError as e:
        emit("log", level="warn", text="Modules not copied from %s: %s" % (
            odir, e.strerror or e))
        return
    emit("log", level="info", text="Copied %d module%s from %s" % (
        len(missing), "" if len(missing) == 1 else "s", odir))


def file_hash(path):
    h = hashlib.sha1()
    try:
        with open(path, "rb") as f:
            h.update(f.read())
    except OSError:
        return None
    return h.hexdigest()


def have_modules(info):
    _, _, mdir = dump_paths(info)
    return os.path.isdir(mdir) and any(is_module(n) for n in os.listdir(mdir))


def uam_changed(folder, built):
    """True if the uam the builds use now would build the pack recorded in
    built differently (o2n_shbuild.py uam_reaches). A record from before
    the uam was recorded goes by the work dir's tools.json, which names the
    uam of its last build."""
    old, old_id = built.get("uam"), built.get("uam_id")
    if not old:
        old, old_id = read_tools_stamp(os.path.join(job_dir(folder), "build"))
    if not old:
        return False
    try:
        sb = shbuild_mod()
        uam = sb.uam_path(REPO)
        return os.path.isfile(uam) and bool(
            sb.uam_reaches(uam, old, old_id, sb.record_calls(built.get("pack") or "")))
    except Exception:  # a broken checkout: no advice rather than no state
        return False


def own_shaders_changed(folder, pack):
    """Whether the profile has other shaders written for the game, or other
    lines for its shader pack, than this pack was built with."""
    try:
        return shbuild_mod().recipe_changed(pack, profile_dir(folder))
    except (Exception, SystemExit):  # a broken checkout: no advice rather than no state
        return False


def read_tools_stamp(build_dir):
    """(uam hash, uam source id) of the work dir's last build, by its
    tools.json (o2n_shbuild.py); (None, None) without one."""
    try:
        with open(os.path.join(build_dir, "tools.json"), encoding="utf-8") as f:
            tools = json.load(f)
        return tools.get("uam") or None, tools.get("uam_id") or None
    except (OSError, ValueError, AttributeError):
        return None, None


def keep_built_uam(folder, build_dir):
    """Writes the uam of the finished pack into its record when the record
    has none (a pack from before the uam was recorded), while tools.json
    still names it: the build about to start rewrites tools.json before its
    compiles, and one that stops must leave the pack's own uam."""
    built = (read_job_file(folder) or {}).get("built") or {}
    if not built or built.get("uam"):
        return
    uam, uam_id = read_tools_stamp(build_dir)
    if uam:
        write_job(folder, built=dict(built, uam=uam, **({"uam_id": uam_id} if uam_id else {})))


PACK_CHECK_NAME = "pack-check.json"


def chosen_pack_advice(folder, pack):
    """Why a pack chosen by hand needs building again, or None. Its
    shaders.uam.json (o2n_shbuild.py) names the uam that built it; a pack
    from before that record is checked for shaders a uam before the dFdy fix
    built (o2n_shpack.py old_dfdy_count), once per pack file."""
    uam = uam_bin()
    try:
        sb = shbuild_mod()
        old, old_id = sb.read_uam_record(pack)
        if old:
            if os.path.isfile(uam) and sb.uam_reaches(uam, old, old_id, sb.record_calls(pack)):
                return "The shader compiler has changed"
            return None
        sig = []
        d = os.path.dirname(os.path.abspath(pack))
        for name in sorted(os.listdir(d)):
            if name.startswith("shaders.") and name.endswith(".pack"):
                st = os.stat(os.path.join(d, name))
                sig.append([name, st.st_size, st.st_mtime_ns])
        check = os.path.join(job_dir(folder), PACK_CHECK_NAME)
        try:
            with open(check) as f:
                doc = json.load(f)
        except (OSError, ValueError):
            doc = {}
        if not (isinstance(doc, dict) and doc.get("pack") == os.path.abspath(pack)
                and doc.get("sig") == sig and isinstance(doc.get("old_dfdy"), int)):
            sys.path.insert(0, os.path.join(REPO, "tools", "host"))
            try:
                import o2n_shpack
            finally:
                sys.path.pop(0)
            doc = {"pack": os.path.abspath(pack), "sig": sig,
                   "old_dfdy": o2n_shpack.old_dfdy_count(pack)}
            os.makedirs(job_dir(folder), exist_ok=True)
            with open(check + ".tmp", "w") as f:
                json.dump(doc, f)
            replace_file(check + ".tmp", check)
    except Exception:  # an unreadable pack or a broken checkout: no advice
        return None
    if doc["old_dfdy"]:
        n = doc["old_dfdy"]
        return ("A shader compiler fix changed %d shader%s" %
                (n, "" if n == 1 else "s"))
    return None


def pack_state(info, folder):
    """(ok, detail) of the game's shader pack: built by the app from this
    dump and these modules, or chosen by hand."""
    pack = os.path.expanduser(info["local"].get("shader_pack") or "")
    if not pack:
        return False, "Not built yet"
    if not os.path.isfile(pack):
        return False, "%s not found. Connect its drive, then refresh" % pack
    built = ((read_job_file(folder) or {}).get("built")) or {}
    if built.get("pack") and os.path.abspath(built["pack"]) == os.path.abspath(pack):
        if not same_dump(built.get("stamp"), info):
            return False, "%s was built from other game files" % pack
        if old_stamp(built.get("stamp")):
            upgrade_built_stamp(folder, info)
        have = built.get("dlc") or []
        if any(e not in have for e in dlc_built(dlc_scan(info)[1])):
            # A DLC added or changed since the build.
            return False, "The DLC has changed"
        if uam_changed(folder, built):
            # A rebuild compiles only the shaders the new uam changes
            # (tools/shaders/uam/changes.json).
            return False, "The shader compiler has changed"
        if own_shaders_changed(folder, pack):
            return False, "The game's own shaders have changed"
        return True, pack
    advice = chosen_pack_advice(folder, pack)
    if not advice and own_shaders_changed(folder, pack):
        advice = "The game's own shaders have changed"
    if advice:
        return False, advice
    return True, pack


# --- what was copied to the card -------------------------------------------

COPIED_NAME = "copied.json"
COPY_PARTS = ("title", "code", "ini", "pack", "movies", "romfs", "dlc")
COPY_TITLES = {"title": "Title", "code": "Game code", "ini": "Game patches",
               "pack": "Shader pack", "movies": "Movie pack", "romfs": "Game data",
               "dlc": "DLC"}


def copied_path(folder):
    return os.path.join(profile_dir(folder), COPIED_NAME)


def read_copied_doc(folder):
    try:
        with open(copied_path(folder)) as f:
            data = json.load(f)
    except (OSError, ValueError):
        return {}
    return data if isinstance(data, dict) else {}


def read_copied(folder):
    parts = read_copied_doc(folder).get("parts")
    return parts if isinstance(parts, dict) else {}


def save_copied(folder, parts, card, removed_title=True, card_version=True, card_items=True):
    """removed_title: the title's record from before its file was removed
    on the card (drop_copied), so a copy of the same title asks for no
    reinstall; True keeps the one recorded, None drops it. card_version: the
    version the console starts (card_active_version); card_items: the
    parked versions and DLC on the card (sdftp.py rm_items). For both, True
    keeps the one recorded while the card is the same, None drops it."""
    path = copied_path(folder)
    old = read_copied_doc(folder)
    if removed_title is True:
        removed_title = old.get("removed_title")
    if card_version is True:
        card_version = old.get("card_version") if old.get("card") == card else None
    if card_items is True:
        card_items = old.get("card_items") if old.get("card") == card else None
    doc = {"parts": parts}
    if card:
        doc["card"] = card
    if isinstance(removed_title, dict) and "title" not in parts:
        doc["removed_title"] = removed_title
    if isinstance(card_version, int) and not isinstance(card_version, bool):
        doc["card_version"] = card_version
    if isinstance(card_items, dict):
        doc["card_items"] = card_items
    # One file per process: two writing at once each replace the record
    # whole.
    tmp = "%s.%d.tmp" % (path, os.getpid())
    with open(tmp, "w") as f:
        json.dump(doc, f, indent=1, sort_keys=True)
    replace_file(tmp, path)


def installed_title(done):
    """How the recorded title went in, when it was installed from this
    computer (cmd_install): usb or lan; else None."""
    rec = done.get("title")
    way = rec.get("installed") if isinstance(rec, dict) else None
    return way if way in INSTALL_WAYS else None


def begin_copied(folder, parts):
    """Marks `parts` as part way before their copy starts, until write_copied:
    after a copy that stopped, the card holds neither what was copied before
    nor what is here."""
    done = read_copied(folder)
    for p in parts:
        if isinstance(done.get(p), dict):
            done[p]["part_way"] = True
    save_copied(folder, done, read_copied_doc(folder).get("card"))


def write_copied(folder, now, parts, extra=None):
    """Records `parts` as copied, with what they are now."""
    done = read_copied(folder)
    t = int(time.time())
    for p in parts:
        if now.get(p) is not None:
            done[p] = dict({"stamp": now[p], "time": t}, **((extra or {}).get(p, {})))
            if p == "romfs" and isinstance(now[p], list):
                done.pop("movies", None)  # in the game data now
    save_copied(folder, done, read_copied_doc(folder).get("card"))


# switch/ounce2nx/card-id on the SD card: which card the copy record is for.
CARD_ID_NAME = "card-id"


def card_id(sd, card):
    """The SD card's ID, written on its first copy."""
    path = "%s/%s" % (sd.ROOT, CARD_ID_NAME)
    data = card.read(path)
    cid = data.decode("ascii", "replace").strip() if data else ""
    if not re.fullmatch(r"[0-9a-f]{32}", cid):
        cid = os.urandom(16).hex()
        card.put_bytes((cid + "\n").encode(), path)
    return cid


def same_card(folder, cid):
    """False when the record is for another SD card; then it starts over
    (nothing counts as copied). A record from before card IDs is taken as
    this card's."""
    old = read_copied_doc(folder).get("card")
    if old and old != cid:
        save_copied(folder, {}, cid, None)
        return False
    if not old:
        save_copied(folder, read_copied(folder), cid)
    return True


def game_ini_hash(folder):
    """The game.ini push would write now (sdftp.py ini_text), hashed. A
    profile of several versions adds each other version's own game.ini
    (sdftp.py other_version_inis), so a change to another version's words is
    copied too: the settings app switches to that one."""
    sd = script("sdftp", "sdftp.py")
    try:
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            _, text = sd.ini_text(profile_dir(folder))
            others = sd.other_version_inis(profile_dir(folder))
    except BaseException:  # a profile it refuses: nothing to compare
        return None
    h = hashlib.sha1(text)
    for v, data in others:
        h.update(b"\0%d\0" % v + data)
    return h.hexdigest()


def profile_choice(sd, folder, key):
    """The profile's off or on for key, as push reads it; None for a value it
    refuses (the push says so)."""
    try:
        with contextlib.redirect_stderr(io.StringIO()):
            return sd.read_choice(profile_dir(folder), key, ("off", "on"))
    except SystemExit:
        return None


def copy_now(info, folder):
    """Each part as push would copy it now; None: nothing to copy. A title
    with the game's files is the one part of its game."""
    if info["packed"]:
        return {"title": file_stamp(update_path(info) if update_record(info) else nsp_path(info))}
    sd = script("sdftp", "sdftp.py")
    exefs, romfs, _ = dump_paths(info)
    # A dump of another update is not sent: the console would refuse it.
    have_dump = (bool(info["local"].get("exefs")) and os.path.isdir(exefs) and
                 not dump_wrong(info))
    # Only the files push copies (sdftp MODULES): others in the folder are
    # not the game's code.
    code = sorted([n] + (file_stamp(os.path.join(exefs, n)) or [])
                  for n in os.listdir(exefs) if n in sd.MODULES) if have_dump else None
    if code is not None and info["several_versions"]:
        # Each update has its own folder on the card: another one chosen
        # is not on it, though its files may have the same sizes and dates.
        code = [["version", info["version"]]] + code
    now = {
        "title": file_stamp(nsp_path(info)),
        "code": code,
        "ini": game_ini_hash(folder),
        "romfs": romfs if have_dump and os.path.isdir(romfs) else None,
        "pack": None, "movies": None,
    }
    pack = os.path.expanduser(info["local"].get("shader_pack") or "")
    if pack and os.path.isfile(pack):
        pdir = os.path.dirname(os.path.abspath(pack))
        now["pack"] = ([os.path.abspath(pack)] + [file_stamp(p) for p in sd.pack_parts(pack)] +
                       [file_stamp(os.path.join(pdir, sd.PACK_FIX_NAME)),
                        file_stamp(os.path.join(pdir, sd.SBUF_NAME))])
        # Only when it is there, so records made before the table stay equal.
        if os.path.isfile(os.path.join(pdir, sd.GSFOLD_NAME)):
            now["pack"].append(file_stamp(os.path.join(pdir, sd.GSFOLD_NAME)))
        # The card gets it compressed: one copied before that is copied again.
        now["pack"].append("compressed")
    # The converted files go into the game data (sdftp.py push_romfs).
    packs = []
    on = profile_choice(sd, folder, "picture_pack") == "on"
    for key in ("movie_pack",) + (("pictures",) if on else ()):
        movies = os.path.expanduser(info["local"].get(key) or "")
        if movies and os.path.isfile(movies):
            packs += [os.path.abspath(movies), file_stamp(movies)]
    if sd.placeholders_on(dict(info["local"], shader_placeholders=profile_choice(
            sd, folder, "shader_placeholders"))):
        packs.extend(["placeholders", now["pack"]])
    if packs and now["romfs"]:
        now["romfs"] = [now["romfs"], "embedded-v2", *packs]
    now["dlc"] = dlc_copy_stamp(info, folder, have_dump)
    return now


def dlc_copy_stamp(info, folder, have_dump):
    """The DLC part as push-dlc would copy it now: [[id, version, files,
    bytes, newest]] of the DLC that are on; [] for none after a copy with
    some (the card's are turned off then); None: nothing to copy, or the
    DLC or the game's dump not there to tell."""
    chosen = os.path.expanduser(info["local"].get("dlc") or "")
    if not have_dump or (chosen and not os.path.isdir(chosen)):
        return None
    stamp = [[d["id"], d["version"], d["files"], d["bytes"], d["newest"]]
             for d in dlc_scan(info)[1] if d["on"]]
    old = read_copied(folder).get("dlc")
    return stamp if stamp or (isinstance(old, dict) and old.get("stamp")) else None


def title_icon(info):
    """The icon built into the title (pack-game.py's <name>.nsp.json)."""
    return (update_record(info) or nsp_record(info) or {}).get("icon")


def copied_code_stamp(stamp, modules):
    """A game code copy record's stamp with only the files push copies (and the version
    entry): records from before the stamp left the other files out still
    list them."""
    if not isinstance(stamp, list):
        return stamp
    return [e for e in stamp
            if isinstance(e, list) and e and (e[0] == "version" or e[0] in modules)]


def card_version(info, folder):
    """The version the console starts, as the last card read found it
    (card_active_version), for a profile of several versions; else None."""
    v = read_copied_doc(folder).get("card_version") if info["several_versions"] else None
    return v if isinstance(v, int) and not isinstance(v, bool) else None


def copy_state(info, folder, now=None):
    now = now if now is not None else copy_now(info, folder)
    done = read_copied(folder)
    modules = script("sdftp", "sdftp.py").MODULES
    data = now.get("romfs")
    if isinstance(data, list) and [x.get("stamp") if isinstance(x, dict) else None for x in (
            done.get("romfs"), done.get("movies"))] == [data[0], data[1:]]:
        # Copied with the converted files beside the game data (movies.pack),
        # where the runtime serves the same ones: up to date.
        now = dict(now, romfs=data[0], movies=data[1:])
    # The console starts another version than the one chosen here (switched
    # in the settings app): the next copy switches it back, so the code and
    # game.ini count as changed (push-ini parks and restores the folders).
    cv = card_version(info, folder)
    switched = cv is not None and info["version"] is not None and cv != info["version"]
    parts = []
    big = bool(now.get("title")) and title_too_big(info, folder) != 0
    for pid in ("title",) if info.get("packed") else COPY_PARTS:
        cur, old = now.get(pid), done.get(pid)
        installed = old.get("installed") if isinstance(old, dict) and pid == "title" else None
        if pid == "title" and cur is not None and big and not installed:
            # Not for the SD card (FAT32): installed from this computer. One
            # installed from here is copied or changed, as a copy is.
            parts.append({"id": pid, "title": COPY_TITLES[pid], "status": "pc",
                          "time": old.get("time") if isinstance(old, dict) else None,
                          "installed": installed})
            continue
        if cur is None:
            if pid == "movies" and isinstance(old, dict) and not isinstance(data, list):
                status = "removed"  # copied before, none now: off the card
            elif pid in ("pack", "movies") or (
                    pid == "dlc" and not (isinstance(old, dict) and old.get("stamp"))):
                continue  # none chosen or built: not part of the game yet
            else:
                status = "missing"
        elif not isinstance(old, dict):
            status = "never"
        elif old.get("part_way") or (copied_code_stamp(old.get("stamp"), modules)
                                     if pid == "code" else old.get("stamp")) != cur:
            status = "changed"
        else:
            status = "copied"
        if status == "copied" and switched and pid in ("code", "ini"):
            status = "changed"
        parts.append({"id": pid, "title": COPY_TITLES[pid], "status": status,
                      "time": old.get("time") if isinstance(old, dict) else None})
        if pid == "title":
            # How the title went: usb or lan (cmd_install), None for a copy
            # to the card's install/.
            parts[-1]["installed"] = installed
    return parts


def job_failure_from_log(log, start):
    """The error the job wrote last, from its log."""
    try:
        with open(log, "rb") as f:
            f.seek(start)
            lines = f.read().decode("utf-8", "replace").splitlines()
    except OSError:
        return "The build ended at once"
    for line in reversed(lines):
        try:
            o = json.loads(line)
        except ValueError:
            continue
        if o.get("t") == "error":
            return o.get("text") or "The build ended at once"
    return (lines[-1] if lines else "") or "The build ended at once"


def cmd_shaders(args):
    """Starts building the game's shader pack in the background."""
    if len(args) != 1:
        raise Failure("usage", "usage: shaders <folder>")
    folder = args[0]
    profile_dir(folder)
    info = game_info(folder)
    ok, why = dump_check(info)
    if not ok:
        raise Failure("no_dump", why, "Choose the game files first")
    if job_running(folder, job_version(folder)):
        raise Failure("running", "The shader pack is already being built")
    # The job (started below) keeps this dump and its version.
    exefs = info["local"].get("exefs") or ""
    pm = profile_mod()
    pin_version(folder, pm.version_for(profile_dir(folder), exefs)
                if info["several_versions"] else None)
    os.environ[JOB_DUMP_ENV] = exefs
    os.environ[JOB_DLC_ENV] = json.dumps(job_dlc(info))
    check_output()
    if info["loads_modules"] and not have_modules(info):
        raise Failure("no_modules", "Some of this game's shaders are in its modules",
                      "Fetch the modules first")
    if not os.environ.get("O2N_SHBUILD"):
        checks = {c["id"]: c for c in doctor_checks()}
        missing = [checks[i]["title"] for i in ("shader_tools", "dotnet", "shader_python")
                   if checks[i]["status"] != "ok"]
        if missing:
            raise Failure("no_tools", "Missing: %s" % ", ".join(missing),
                          "Set them up in Setup")
    d = job_dir(folder)
    os.makedirs(d, exist_ok=True)
    free = free_bytes(d)
    log = os.path.join(d, JOB_LOG)
    if os.path.isfile(log) and os.path.getsize(log) > LOG_KEEP:
        replace_file(log, log + ".1")
    start = os.path.getsize(log) if os.path.isfile(log) else 0
    run_id = "%x-%x" % (int(time.time() * 1000), os.getpid())
    argv = [sys.executable, "-I", "-X", "utf8", os.path.abspath(__file__), "--repo", REPO, "job-run",
            "shaders", folder, run_id]
    out = open(log, "ab")
    kw = {"stdin": subprocess.DEVNULL, "stdout": out, "stderr": subprocess.STDOUT,
          "cwd": REPO}
    if os.name == "nt":
        # Its own group, outside the front end's job object: it keeps
        # running when the app closes. Its own console without a window
        # (CREATE_NO_WINDOW), which the compilers it starts share: without
        # a console (DETACHED_PROCESS) each of them would open a window.
        kw["creationflags"] = 0x08000000 | 0x00000200 | 0x01000000
    else:
        kw["start_new_session"] = True
    try:
        p = subprocess.Popen(argv, **kw)
    except OSError:
        if os.name != "nt":
            raise
        # A job object that allows no breakaway: the build then ends with
        # the app.
        kw["creationflags"] &= ~0x01000000
        p = subprocess.Popen(argv, **kw)
    out.close()
    # Back only once the job runs: a watch started right after must not
    # find the last build's state.
    deadline = time.time() + 30
    while (read_job_file(folder) or {}).get("id") != run_id:
        if p.poll() is not None:
            raise Failure("job_failed", redact(job_failure_from_log(log, start)),
                          "See Activity for details")
        if time.time() > deadline:
            raise Failure("job_failed", "The build did not start")
        time.sleep(0.1)
    mem = total_memory()
    return {"started": True, "dir": d, "free": free,
            "low_space": free is not None and free < WORK_FREE,
            "low_memory": bool(mem) and mem < LOW_MEMORY}


PROGRESS = [
    (re.compile(r"o2n_shextract: (\d+)/(\d+) files"), "extract", "files",
     "Part 1 of 3, finding the shaders"),
    (re.compile(r"o2n_shbuild: translated (\d+) of (\d+)(?:, about (\d+) s left)?"), "translate",
     "shaders", "Part 2 of 3, translating"),
    (re.compile(r"o2n_shbuild: compiled (\d+) of (\d+)(?:, about (\d+) s left)?"), "compile",
     "sources", "Part 3 of 3, compiling"),
    # o2n_shbuild's second version of each shader (without one translator step)
    (re.compile(r"o2n_shbuild: second version: translated (\d+) of (\d+)(?:, about (\d+) s left)?"),
     "translate", "shaders", "Part 3 of 3, second version: translating"),
    (re.compile(r"o2n_shbuild: second version: compiled (\d+) of (\d+)(?:, about (\d+) s left)?"),
     "compile", "sources", "Part 3 of 3, second version: compiling"),
]
SHADERS_FAILED = 3  # o2n_shbuild.py: some shaders did not build


def time_left_text(secs, this_part=False):
    """"about 1 h 35 min left": rounded to 5 minutes from 10 minutes on."""
    secs = max(int(secs), 0)
    if secs < 60:
        t = "less than a minute"
    else:
        m = (secs + 30) // 60
        if m >= 10:
            m = (m + 2) // 5 * 5
        h, m = divmod(m, 60)
        t = "about " + " ".join(x for x in ("%d h" % h if h else "", "%d min" % m if m else "")
                                if x)
    return t + " left" + (" in this part" if this_part else "")


def run_tool(folder, step, argv, *, env=None):
    write_job(folder, step=step)
    emit("log", level="info", text=redact("%s: %s" % (step, " ".join(
        os.path.basename(a) if os.path.isabs(a) and a.endswith(".py") else a for a in argv))))
    p = subprocess.Popen(argv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, encoding="utf-8", errors="replace", cwd=REPO,
                         creationflags=CREATE_NO_WINDOW, env=env)
    last = ""
    for line in p.stdout:
        line = line.rstrip()
        if not line:
            continue
        last = line
        for pat, task, unit, text in PROGRESS:
            m = pat.search(line)
            if m:
                extra = {}
                if m.lastindex and m.lastindex >= 3 and m.group(3):
                    # The compile follows a translation; the first
                    # version's compile is not the last part when a second
                    # version follows.
                    more = task == "translate" or (
                        os.environ.get("O2N_SHADER_BEST_OF_TWO", "").strip() == "1" and
                        "second version" not in text)
                    extra = {"eta_sec": int(m.group(3)), "eta": int(m.group(3)),
                             "left": time_left_text(int(m.group(3)), more)}
                if task in ("translate", "compile"):
                    eta = SHADER_ETA.fullmatch(line, m.end())
                    if eta:
                        hours, minutes, seconds = (int(part or 0) for part in eta.groups())
                        extra["eta_sec"] = hours * 3600 + minutes * 60 + seconds
                emit("progress", task=task, done=int(m.group(1)), total=int(m.group(2)),
                     unit=unit, text=text, **extra)
                if task == "extract":
                    emit("log", level="info", text=redact(line))
                break
        else:
            emit("log", level="info", text=redact(line))
    rc = p.wait()
    if rc != 0:
        raise Failure("tool_failed", redact("%s stopped (exit %d): %s" % (step, rc, last)),
                      "The Activity page has its output.")


def summary_skipped(path):
    """The 'skipped:' lines of the extractor's summary.txt: [(count, why)]."""
    out, inside = [], False
    try:
        with open(path) as f:
            for line in f:
                if line.startswith("skipped:"):
                    inside = True
                elif inside and line.startswith("  "):
                    n, _, why = line.strip().partition(" ")
                    if n.isdigit():
                        out.append((int(n), why))
                elif inside:
                    break
    except OSError:
        pass
    return out


def count_skipped(rows):
    """summary_skipped's rows as the job's counts: the shaders that could not
    be read, and those of a stage the Switch 1's GPU does not have (task,
    mesh, ray tracing)."""
    none = sum(n for n, why in rows if re.match(r"stage (ts|ms|rt)\b", why))
    return {"skipped": sum(n for n, _ in rows) - none, "unsupported": none}


def build_options():
    """The front end's shader build settings as o2n_shbuild.py options: a
    value that is unset or not a positive number leaves its default."""
    out = []
    jobs = os.environ.get("O2N_SHADER_JOBS", "").strip()
    if jobs.isdigit() and int(jobs) > 0:
        out += ["-j", str(int(jobs))]
    mem = os.environ.get("O2N_SHADER_MEM_GIB", "").strip()
    try:
        if mem and float(mem) > 0:
            out += ["--mem-gib", mem]
    except ValueError:
        pass
    if os.environ.get("O2N_SHADER_BEST_OF_TWO", "").strip() == "1":
        out.append("--best-of-two")
    if os.environ.get("O2N_SHADER_FIX_PACK", "").strip() == "1":
        out.append("--fix-pack")
    return out


def cmd_job_run(args):
    """The job itself (started by 'shaders'; its output is the job log)."""
    if len(args) != 3 or args[0] != "shaders":
        raise Failure("usage", "usage: job-run shaders <folder> <id>")
    folder, run_id = args[1], args[2]
    profile_dir(folder)
    pin_version(folder)  # the version the start chose (inherited), else now
    d = job_dir(folder)
    os.makedirs(d, exist_ok=True)
    lock = JobLock(d)
    if not lock.acquire():
        raise Failure("running", "The shader pack is being built already.")
    try:
        log = os.path.join(d, JOB_LOG)
        write_job(folder, id=run_id, kind="shaders", state="running", pid=os.getpid(),
                  started=time.time(), ended=None,
                  log_from=os.path.getsize(log) if os.path.isfile(log) else 0,
                  step="start", error="", fix=None, failed=None, skipped=0, pack="")
        info = game_info(folder)
        if os.environ.get(JOB_DUMP_ENV):
            info["local"]["exefs"] = os.environ[JOB_DUMP_ENV]
        exefs, romfs, _ = dump_paths(info)
        stamp = dump_stamp(info)
        try:
            dlc = [(int(i), str(r), e) for i, r, e in json.loads(os.environ[JOB_DLC_ENV])]
        except (KeyError, ValueError, TypeError):
            dlc = job_dlc(info)
        extract_dir = os.path.join(d, "extract")
        build_dir = os.path.join(d, "build")
        keep_built_uam(folder, build_dir)
        # Into the output folder when one is chosen (kept for this build
        # even if the choice changes meanwhile).
        pack = profile_mod().pack_path(folder, work_version(folder)) or \
            os.path.join(d, "shaders.pack")
        os.makedirs(os.path.dirname(pack), exist_ok=True)
        extract, build, vpy = tool_paths()
        if not os.path.isfile(vpy):
            vpy = sys.executable
        identity = extractor_identity(extract)
        want = {"dump": stamp, **identity}
        if dlc:
            want["dlc"] = [e for _i, _r, e in dlc]
        stamp_file = os.path.join(extract_dir, "stamp.json")
        try:
            with open(stamp_file) as f:
                had = json.load(f)
            kept = extraction_reusable(had, want, extract_dir, info) and had.get("dlc", []) == want.get("dlc", [])
        except (OSError, ValueError):
            had, kept = None, False
        if kept:
            emit("log", level="info", text="extract: kept (matching dump and extractor output)")
        else:
            if os.path.isfile(stamp_file):
                os.unlink(stamp_file)
            args = [vpy, "-I", "-X", "utf8", extract] + shader_job_options() + [x for i, r, _e in dlc for x in ("--romfs", "dlc%d=%s" % (i, r))]
            if identity.get("extract_format", 0) >= 4:
                local_ini = os.path.join(profile_dir(folder), profile_mod().LOCAL_NAME)
                run_tool(folder, "extract", args + ["--ue-local-ini", local_ini, extract_dir],
                         env={**os.environ, JOB_DUMP_ENV: exefs})
            else:
                run_tool(folder, "extract", args + [exefs, romfs, extract_dir])
        skipped = summary_skipped(os.path.join(extract_dir, "summary.txt"))
        for n, why in skipped:
            emit("log", level="warn", text="extract skipped %d: %s" % (n, why))
        write_job(folder, skipped=sum(n for n, _ in skipped))
        aes_errors = [why for _, why in skipped if why.startswith("Unreal AES: ")]
        if aes_errors:
            raise Failure("ue_aes", aes_errors[0], "Check ue_aes_key_file in this game's local.ini.")
        for _, why in skipped:
            if why.startswith("Unreal Oodle:"):
                raise Failure("ue_oodle", why, "See tools/shaders/ooz/README.md in the checkout.")
        if not kept or had != want:
            with open(stamp_file + ".tmp", "w") as f:
                json.dump(want, f)
            os.replace(stamp_file + ".tmp", stamp_file)
        try:
            with open(os.path.join(extract_dir, "shaders.tsv")) as f:
                found = sum(1 for _ in f) - 1  # the header line
        except OSError:
            found = 0
        if found <= 0:
            raise Failure("no_shaders", "The extractor found no shaders in the dump.",
                          "It does not read this game's shader files yet.")
        run_tool(folder, "build", [sys.executable, "-I", "-X", "utf8", build, "--profile",
                                   profile_dir(folder), "--pack", pack, "--allow-partial"] + build_options() +
                 [extract_dir, build_dir])
        failed = 0
        try:
            with open(os.path.join(build_dir, "failed.txt")) as f:
                failed = sum(1 for l in f if l.strip())
        except OSError:
            pass
        choose_pack(folder, "shader_pack", pack)
        ended = time.time()
        built = {"pack": pack, "stamp": stamp, "failed": failed, "ended": ended}
        if dlc:
            built["dlc"] = [e for _i, _r, e in dlc]
        uam, uam_id = read_tools_stamp(build_dir)  # the uam that built it
        built.update({k: v for k, v in (("uam", uam), ("uam_id", uam_id)) if v})
        write_job(folder, state="done", step="done", failed=failed, pack=pack, ended=ended,
                  built=built)
        return {"pack": pack, "failed": failed}
    except Failure as e:
        write_job(folder, state="failed", error=e.text, fix=e.fix or None, ended=time.time())
        raise
    except Exception as e:
        write_job(folder, state="failed", error=redact(str(e)), ended=time.time())
        raise
    finally:
        lock.release()


def cmd_job_status(args):
    if len(args) != 1:
        raise Failure("usage", "usage: job-status <folder>")
    profile_dir(args[0])
    pin_version(args[0], job_version(args[0]))
    return {"job": read_job(args[0])}


def cmd_job_watch(args):
    """Follows the job log from the job's start until it ends: its progress
    and log lines, then the job's state as the result."""
    if len(args) != 1:
        raise Failure("usage", "usage: job-watch <folder>")
    folder = args[0]
    profile_dir(folder)
    pin_version(folder, job_version(folder))
    job = read_job(folder)
    if not job:
        raise Failure("no_job", "No shader pack built yet")
    log = os.path.join(job_dir(folder), JOB_LOG)
    pos = job.get("log_from", 0)
    buf = b""
    while True:
        alive = job_running(folder)
        try:
            with open(log, "rb") as f:
                f.seek(pos)
                chunk = f.read()
        except OSError:
            chunk = b""
        pos += len(chunk)
        buf += chunk
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            try:
                o = json.loads(line.decode("utf-8", "replace"))
            except ValueError:
                o = {"t": "log", "level": "warn", "text": line.decode("utf-8", "replace")}
            t = o.get("t")
            if t in ("log", "progress"):
                emit(t, **{k: v for k, v in o.items() if k != "t"})
            elif t == "error":
                emit("log", level="warn", text=o.get("text", ""))
        if not alive and not chunk:
            break
        time.sleep(0.5)
    job = read_job(folder)
    if job.get("state") == "failed":
        raise Failure("job_failed", job.get("error") or "The build stopped.",
                      job.get("fix") or "See Activity for details")
    if job.get("state") == "stopped":
        raise Failure("job_stopped", "The build was stopped",
                      "Build again to continue")
    return {"job": job}


def cmd_job_stop(args):
    if len(args) != 1:
        raise Failure("usage", "usage: job-stop <folder>")
    folder = args[0]
    profile_dir(folder)
    pin_version(folder, job_version(folder))
    if not job_running(folder):
        return {"stopped": False}
    # The holder writes its own ID first thing; until then, wait.
    deadline = time.time() + 10
    job = read_job_file(folder) or {}
    while job.get("state") != "running" and time.time() < deadline:
        time.sleep(0.1)
        job = read_job_file(folder) or {}
    pid = int(job.get("pid") or 0)
    if not pid or not job_running(folder):
        return {"stopped": False}
    if os.name == "nt":
        subprocess.run(["taskkill", "/T", "/F", "/PID", str(pid)], capture_output=True)
    else:
        import signal
        try:
            os.killpg(pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
        deadline = time.time() + 15
        while job_running(folder) and time.time() < deadline:
            time.sleep(0.2)
        if job_running(folder):
            try:
                os.killpg(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
    deadline = time.time() + 10
    while job_running(folder) and time.time() < deadline:
        time.sleep(0.2)
    if job_running(folder):
        raise Failure("stop_failed", "The build did not stop")
    write_job(folder, state="stopped", ended=time.time())
    return {"stopped": True}


# --- the card -----------------------------------------------------------

class CardProgress:
    """o2n_card's progress, as progress lines: at most four a second over
    all files (files found the same on the card come many a second), and
    the line that ends a copy (a file, or all of the game data)."""

    last = 0.0  # when the last line went, for any file

    def __init__(self, name, size, done_before, total):
        self.name, self.size, self.before, self.total = name, size, done_before, total
        self.sent, self.skip = 0, 0

    def __call__(self, n):
        self.sent += n
        now = time.time()
        done = self.before + self.skip + self.sent
        if now - CardProgress.last < 0.25 and done < self.total:
            return
        CardProgress.last = now
        emit("progress", task="copy", done=done, total=self.total, unit="bytes",
             text=self.name)


def open_card(via):
    sd = script("sdftp", "sdftp.py")
    sd.REPO = REPO  # build/ and games/ of the checkout read (--repo)
    oc = sd.o2n_card
    oc.Progress = CardProgress
    # The SHA-256s of the game's files for the lists: one cache with the
    # packed title's build (O2N_WORK is the work folder there).
    oc.CACHE_DIR = work_root()
    via = via or os.environ.get("O2N_VIA")
    if (via or "").strip() == NO_FOLDER:
        raise Failure("no_card", "No SD card folder is chosen", fix_for("console_folder"))
    try:
        return sd, oc.open_card(via, repo=REPO)
    except oc.CardError as e:
        # What helps depends on the way: FTP, USB or a card folder.
        way = (via or "ftp").strip()
        raise Failure("no_card", redact(str(e)), e.fix or
                      fix_for("console" if way == "ftp" else
                              "console_usb" if way in ("usb", "mtp") else "console_folder"))


def card_failure(sd, card, e):
    """An error during a copy that o2n_card has no words for: a file here or
    on the card (full, pulled out), the FTP app's answer, a lost connection."""
    import traceback
    emit("log", level="warn", text=redact(traceback.format_exc(limit=4)))
    if isinstance(e, sd.FtpError):
        return Failure("card_error", redact("The FTP app on the console answered: %s" % e))
    if isinstance(e, OSError) and (e.filename or not isinstance(card, sd.o2n_card.FtpCard)):
        return Failure("card_error", redact("%s: %s" % (e.filename or card.label,
                                                        e.strerror or e)))
    return Failure("card_error", "The connection to the console was lost",
                   "Check the FTP app on the console, then try again")


def with_card(via, fn):
    """fn(sd, card) with the card open; the file lists of what it changed
    are written when it went well (a step that stopped leaves them out)."""
    sd, card = open_card(via)
    try:
        with scripts_output():
            res = fn(sd, card)
            card.finish_lists()
            return res
    except sd.o2n_card.CardError as e:
        raise Failure("card_error", redact(str(e)), e.fix)
    except (OSError, EOFError, sd.FtpError) as e:
        raise card_failure(sd, card, e)
    finally:
        try:
            card.close()
        except Exception:
            pass


def cmd_card(args, via):
    def fn(sd, card):
        root = sd.ROOT if hasattr(sd, "ROOT") else "/switch/ounce2nx"
        games = sorted(n for n in card.list(root + "/games")) if card.exists(root) else []
        names = [posixpath_base(g) for g in games]
        dropped, followed = reconcile_copied(sd, card, names) if card.exists(root) else ({}, {})
        return {"reachable": True, "ounce2nx": card.exists(root), "games": names,
                "dropped": dropped, "followed": followed}
    return with_card(via, fn)


def reconcile_copied(sd, card, on_card, folders=None):
    """Brings each game's copy record (or those of `folders`) up to the
    card, when the record is this card's: parts removed on the console (the
    settings app's Remove) come off it, DLC turned on or off there are taken
    over (follow_dlc) and the version the console starts is kept
    (card_active_version). Returns (dropped, followed): {folder: [parts]}
    and {folder: {"dlc_on", "dlc_off", "card_version"}} of what changed.
    Reads the card only."""
    cid = read_card_id(sd, card)
    out, followed = {}, {}
    d = games_dir()
    if folders is None:
        folders = sorted(os.listdir(d)) if os.path.isdir(d) else []
    for folder in folders:
        if not os.path.isfile(os.path.join(d, folder, "profile.ini")):
            continue
        done = read_copied(folder) if os.path.isfile(copied_path(folder)) else {}
        if not cid or read_copied_doc(folder).get("card") != cid:
            continue
        try:
            prof = sd.read_profile(os.path.join(d, folder))
        except SystemExit:
            continue
        if not done:
            # Nothing on the record (an uninstall): only what is left on the
            # card to remove one by one, and the version it starts.
            items = sd.rm_items(card, prof["folder"]) if prof["folder"] in on_card else \
                {"parked": [], "dlc": []}
            got = {}
            cv = card_active_version(sd, card, prof["folder"]) \
                if sd.o2n_profile.versions(os.path.join(d, folder)) and \
                prof["folder"] in on_card else None
            if set_card_version(folder, cv):
                got["card_version"] = cv
            if set_card_items(folder, items):
                got["card_items"] = items
            if got:
                followed[folder] = got
            continue
        title = sd.o2n_profile.title_name(prof["name"], prof["folder"])
        # A stopped copy's .part file and the modules the game saved are not
        # the copied part.
        parts = [p for p in sd.RM_PARTS if p != "fix"] if prof["folder"] in on_card else []
        targets = sd.rm_targets(card, prof["folder"], parts)
        have = {p for p, path in targets if p != "romfs" and
                not path.endswith(".part") and not path.endswith("/modules")}
        if sd.titles_there(card, title):
            have.add("title")
        several = bool(sd.o2n_profile.versions(os.path.join(d, folder)))
        if prof["folder"] in on_card:
            if isinstance(done.get("romfs"), dict) and romfs_copy_present(
                    sd, card, prof["folder"], done["romfs"], targets):
                have.add("romfs")
            names = card.list("%s/games/%s" % (sd.ROOT, prof["folder"]))
            if "game.ini" in names:
                have.add("ini")
            if "shaders.pack" not in names:
                have.discard("pack")
            if several:
                # The code and data copied are one version's: they count
                # only while its own folder (active or parked) holds them.
                for part, subs in (("code", ("exefs",)), ("romfs", ("romfs", sd.ROMFS_PACK_DIR, sd.o2n_romfs_pack.IMAGE_DIR))):
                    v = copied_version(sd, done.get(part), part)
                    if v is not None and not version_holds(sd, card, prof["folder"], v, subs):
                        have.discard(part)
                # The game.ini copied goes into the code's version folder
                # too (the settings app switches to it): without it there,
                # the patches are due again.
                v = copied_version(sd, done.get("code"), "code")
                if v is not None and not version_holds(sd, card, prof["folder"], v,
                                                       ("game.ini",)):
                    have.discard("ini")
        # A title installed from this computer (cmd_install) never was in
        # install/: the card does not tell whether it is still installed.
        gone = [p for p in COPY_PARTS if p in done and p not in have and
                not (p == "title" and installed_title(done))]
        if gone:
            drop_copied(folder, gone)
            out[folder] = gone
        got = {}
        items = sd.rm_items(card, prof["folder"]) if prof["folder"] in on_card else \
            {"parked": [], "dlc": []}
        if prof["folder"] in on_card:
            try:
                info = game_info(folder)
                # A packed title carries its DLC: the card's are not its own.
                got = {} if info.get("packed") else follow_dlc(sd, card, folder, prof["folder"], info)
            except Failure:
                got = {}
            # A DLC removed on the console (neither <id> nor <id>.off left)
            # goes again with the next copy.
            rec = read_copied(folder).get("dlc")
            stamp = rec.get("stamp") if isinstance(rec, dict) else None
            ids = [e[0] for e in stamp if isinstance(e, list) and e and e[0] not in items["dlc"]] \
                if isinstance(stamp, list) else []
            if ids and drop_copied_dlc(folder, ids):
                out[folder] = out.get(folder, []) + ([] if "dlc" in out.get(folder, []) else
                                                     ["dlc"])
        cv = card_active_version(sd, card, prof["folder"]) \
            if several and prof["folder"] in on_card else None
        if set_card_version(folder, cv):
            got["card_version"] = cv
        if set_card_items(folder, items):
            got["card_items"] = items
        if got:
            followed[folder] = got
    return out, followed


# --- following the console -------------------------------------------------
# The settings app switches a game's version and turns its DLC on or off on
# the card. The card read (card, and each push before it copies) takes that
# over when the copy record is this card's: a DLC turned on or off, unless
# a change made here waits for its copy, and the version the console starts
# (card_version). The version chosen here never follows the card: a copy
# switches the console back.

def card_active_version(sd, card, folder):
    """The version of the game the console starts, as the runtime picks it
    (src/common/dump.c): the highest updates/<n> (digits only) with
    exefs/main, else base with exefs/main; None when there is neither."""
    top = "%s/games/%s" % (sd.ROOT, folder)
    best = None
    for n in card.list(top + "/updates"):
        if re.fullmatch(r"[0-9]+", n) and int(n) <= 0xFFFFFFFF and \
                (best is None or int(n) > best) and \
                card.size("%s/updates/%s/exefs/main" % (top, n)) is not None:
            best = int(n)
    if best is None and card.size(top + "/base/exefs/main") is not None:
        best = 0
    return best


def set_card_version(folder, version):
    """Keeps the version the console starts in the copy record; True when it
    changed."""
    doc = read_copied_doc(folder)
    if doc.get("card_version") == version:
        return False
    save_copied(folder, read_copied(folder), doc.get("card"), card_version=version)
    return True


def set_card_items(folder, items):
    """Keeps the parked versions and DLC on the card (sdftp.py rm_items) in
    the copy record; True when they changed."""
    doc = read_copied_doc(folder)
    if doc.get("card_items") == items:
        return False
    save_copied(folder, read_copied(folder), doc.get("card"), card_items=items)
    return True


def card_items(folder):
    """The parked versions and DLC on the card as the last card read found
    them: {"parked": [numbers], "dlc": [IDs]}; None when not known."""
    items = read_copied_doc(folder).get("card_items")
    if not isinstance(items, dict):
        return None
    parked = items.get("parked")
    dlc = items.get("dlc")
    if not isinstance(parked, list) or not isinstance(dlc, list) or \
            not all(isinstance(v, int) and not isinstance(v, bool) and v >= 0 for v in parked) or \
            not all(isinstance(i, str) and re.fullmatch(r"[0-9a-f]{16}", i) for i in dlc):
        return None
    return {"parked": parked, "dlc": dlc}


def drop_copied_dlc(folder, ids):
    """Takes single DLC off the copy record (removed from the card): while
    they are on here, the DLC part is due again. True when one was there."""
    done = read_copied(folder)
    rec = done.get("dlc")
    stamp = rec.get("stamp") if isinstance(rec, dict) else None
    if not isinstance(stamp, list):
        return False
    keep = [e for e in stamp if not (isinstance(e, list) and e and e[0] in ids)]
    if len(keep) == len(stamp):
        return False
    done["dlc"] = dict(rec, stamp=keep)
    save_copied(folder, done, read_copied_doc(folder).get("card"))
    return True


def copied_version(sd, part, pid):
    """The version a copy record's code or data part was copied from (a
    profile of several versions), else None."""
    stamp = part.get("stamp") if isinstance(part, dict) else None
    if pid == "code" and isinstance(stamp, list):
        v = next((e[1] for e in stamp if isinstance(e, list) and len(e) == 2 and
                  e[0] == "version"), None)
        return v if isinstance(v, int) else None
    if pid == "romfs" and isinstance(stamp, list) and stamp:
        stamp = stamp[0]  # the folder, then the converted files' packs
    if pid == "romfs" and isinstance(stamp, str):
        return sd.o2n_profile.dump_version(os.path.join(os.path.dirname(stamp), "exefs"))
    return None


def version_holds(sd, card, folder, version, names):
    """Whether one of the version's folders on the card (base or
    updates/<n>, parked ones too) holds one of `names`."""
    top = "%s/games/%s" % (sd.ROOT, folder)
    if version == 0:
        subs = [n for n in card.list(top) if n == "base" or n.startswith("base" + sd.PARKED)]
    else:
        subs = ["updates/" + n for n in card.list(top + "/updates")
                if n == str(version) or n.startswith("%d%s" % (version, sd.PARKED))]
    return any(n in card.list("%s/%s" % (top, sub)) for sub in subs for n in names)


def follow_dlc(sd, card, folder, game, info):
    """Takes over the DLC turned on or off on the console. Each DLC has
    three states: the copy record's (on: in the DLC part's stamp),
    local.ini's (dlc_off) and the card's (<id>: on, <id>.off: off). Where
    local.ini matches the record and the card differs, local.ini and the
    record take the card's (no copy is due for it); where local.ini differs
    from the record, the change made here waits for its copy. Returns
    {"dlc_on": [...], "dlc_off": [...]} of the DLC taken over."""
    rec = read_copied(folder).get("dlc")
    stamp = rec.get("stamp") if isinstance(rec, dict) else None
    if not isinstance(stamp, list):
        return {}
    items = [x for x in dlc_scan(info)[1] if x["kind"] != "refused"]
    names = {n.lower() for n in card.list("%s/games/%s/%s" % (sd.ROOT, game, sd.DLC_DIR))}
    old = {e[0]: e for e in stamp if isinstance(e, list) and e and isinstance(e[0], str)}
    on, off = [], []
    for x in items:
        i = x["id"]
        at = True if i in names else False if i + sd.DLC_OFF in names else None
        if at is None or x["on"] != (i in old) or at == (i in old):
            continue
        (on if at else off).append(i)
    if not on and not off:
        return {}
    # local.ini as it is now, not as it was before the card was read: a DLC
    # ticked or unticked here meanwhile keeps its choice.
    now_off = read_keys(profile_dir(folder))[0].get("dlc_off") or ""
    words = [w.lower() for w in now_off.replace(",", " ").split() if sd.DLC_ID_RE.fullmatch(w)]
    cmd_set_local([folder, "dlc_off=" + " ".join(sorted(
        {w for w in words if w not in on} | set(off)))])
    # In the order dlc_copy_stamp gives; a DLC kept on keeps its entry, so
    # one changed here since still shows as changed.
    found = {x["id"] for x in items}
    new = [[x["id"], x["version"], x["files"], x["bytes"], x["newest"]] if x["id"] in on
           else old[x["id"]] for x in items if x["id"] in on or (x["id"] in old and
                                                               x["id"] not in off)]
    new += [e for i, e in old.items() if i not in found]
    done = read_copied(folder)
    done["dlc"] = dict(done["dlc"], stamp=new)
    save_copied(folder, done, read_copied_doc(folder).get("card"))
    return {k: v for k, v in (("dlc_on", on), ("dlc_off", off)) if v}


def posixpath_base(p):
    return p.rstrip("/").rsplit("/", 1)[-1]


PACKED_MARK = "packed.ini"  # in a game's card folder, from its packed title
PACKED_DLC_OFF = "dlc-off.ini"  # beside it: the title's DLC turned off on the console

PUSH = {
    "game": "cmd_push_game", "ini": "cmd_push_ini", "nsp": "cmd_push_nsp",
    "fix": "cmd_push_fix", "romfs": "cmd_push_romfs",
    "pack": "cmd_push_pack", "code": "cmd_push_code", "dlc": "cmd_push_dlc",
}


# The parts each push copies (recorded in copied.json); fix alone records
# nothing, since the pack's record holds the pack and its fix pack together.
PUSH_RECORDS = {"game": ("title", "code", "ini", "pack"), "nsp": ("title",),
                "ini": ("ini",), "romfs": ("romfs",), "fix": (),
                "pack": ("pack",), "code": ("code",), "dlc": ("dlc",)}


def changed_pushes(parts):
    """The pushes that bring the card up to date, cheapest first covered."""
    st = {p["id"]: p["status"] for p in parts}
    stale = ("never", "changed")
    # Without the dump (a drive not connected) the rest still goes: a new
    # title or game.ini needs no dump.
    # Each part on its own: a new pack needs no new title on the console,
    # and goes while the title is not built.
    todo = [push for pid, push in (("code", "code"), ("title", "nsp"), ("ini", "ini"),
                                   ("pack", "pack"), ("romfs", "romfs"), ("dlc", "dlc"))
            if st.get(pid) in stale]
    if st.get("ini") == "missing":
        # The scripts refuse the profile (game_ini_hash): its push says why.
        todo.insert(0, "ini")
    if st.get("movies") == "removed":
        todo.append("unmovies")
    if not todo and st.get("title") == "missing":
        raise Failure("no_nsp", "The title is not built", "Build the title first")
    return todo


def remove_movies(sd, card, d, folder):
    """Takes the movie pack and the pictures off the card (none is chosen
    any more) and out of the copy record."""
    for name in (sd.MOVIES_NAME, sd.PICTURES_NAME):
        path = "%s/games/%s/%s" % (sd.ROOT, read_keys(d)[0].get("folder", folder), name)
        if card.exists(path):
            card.remove(path)
    done = read_copied(folder)
    done.pop("movies", None)
    save_copied(folder, done, read_copied_doc(folder).get("card"))


# --- Remove ------------------------------------------------------------------
# Card parts (sdftp.py rm-game, the settings app's Remove) and the copy record
# parts each takes off: a removed part counts as not copied. fix takes the
# pack's record, which holds the pack and its fix pack together.
REMOVE_RECORDS = {"romfs": ("romfs",), "other": (), "dlc": ("dlc",), "code": ("code",),
                  "pack": ("pack",),
                  "fix": ("pack",),
                  "movies": ("movies",), "logs": (), "settings": (), "all": COPY_PARTS}
# "other": offered only for a profile of several versions (remove_titles).
REMOVE_TITLES = (("romfs", "Game data"), ("other", "Other versions"), ("dlc", "DLC"),
                 ("code", "Game code"),
                 ("pack", "Shader pack"),
                 ("fix", "Shader fix pack"), ("movies", "Movie pack"), ("logs", "Logs"),
                 ("settings", "Settings"))


def remove_card_rows(info, folder):
    """The rows of Remove for the card: each part, but a row for each parked
    version and each DLC the last card read found (other:<version>,
    dlc:<ID>); while that is not known, Other versions (a profile of several
    versions) and DLC whole."""
    items = card_items(folder)
    rows = []
    for p, t in REMOVE_TITLES:
        if p == "other" and items is not None:
            for v in items["parked"]:
                name = info.get("version_names", {}).get(str(v))
                rows.append({"id": "other:%s" % ("base" if v == 0 else v),
                             "title": "Version " + name if name else
                             "Base game" if v == 0 else "Update %d" % v})
        elif p == "dlc" and items is not None:
            rows += [{"id": "dlc:" + i, "title": "DLC %d" % (int(i, 16) & 0xFFF)}
                     for i in items["dlc"]]
        elif p != "other" or info["several_versions"]:
            rows.append({"id": p, "title": t})
    return rows


def read_card_id(sd, card):
    """The SD card's ID, or None: never written here."""
    data = card.read("%s/%s" % (sd.ROOT, CARD_ID_NAME))
    cid = data.decode("ascii", "replace").strip() if data else ""
    return cid if re.fullmatch(r"[0-9a-f]{32}", cid) else None


def record_is_cards(folder, cid):
    """The copy record is this card's (or from before card IDs)."""
    old = read_copied_doc(folder).get("card")
    return not old or (cid is not None and old == cid)


def drop_copied(folder, parts, keep_title=True):
    """keep_title False: an uninstall, after which the installed title is
    deleted too (a copy then asks for an install)."""
    done = read_copied(folder)
    if any(p in done for p in parts) or not keep_title:
        title = done.get("title") if "title" in parts else True
        title = title if keep_title else None
        for p in parts:
            done.pop(p, None)
        if not keep_title:
            done.pop(MODULE_DUMP, None)  # the same title ID, uninstalled
        save_copied(folder, done, read_copied_doc(folder).get("card"),
                    title if isinstance(title, dict) or title is None else True)


def remove_parts(args):
    """The parts asked for; a single version or DLC is other:<version> or
    dlc:<ID> (sdftp.py rm_item)."""
    if len(args) != 2:
        raise Failure("usage", "usage: remove <folder> <part>[,<part>...] [--dry-run]; parts: "
                      "%s, or all; other:<version> and dlc:<ID> one version or DLC" %
                      " ".join(p for p in REMOVE_RECORDS if p != "all"))
    sd = script("sdftp", "sdftp.py")
    parts = [p.lower() if p.startswith("dlc:") else p for p in args[1].split(",") if p]
    if not parts or any(p not in REMOVE_RECORDS and sd.rm_item(p) is None for p in parts) or \
            ("all" in parts and len(parts) > 1):
        raise Failure("usage", "Parts: %s, or all alone; other:<version> and dlc:<ID> one "
                      "version or DLC." % ", ".join(p for p in REMOVE_RECORDS if p != "all"))
    return parts


def cmd_remove(args, via):
    """Deletes parts of a game on the card (sdftp.py rm-game) and takes them
    off the copy record when it is this card's. The app's dialog is the
    question: no --yes here. --dry-run: only what would go."""
    dry = "--dry-run" in args
    args = [a for a in args if a != "--dry-run"]
    parts = remove_parts(args)
    folder = args[0]
    d = profile_dir(folder)

    def fn(sd, card):
        prof = sd.read_profile(d)
        if dry:
            targets = sd.remove_game(card, prof["folder"], parts, dry=True)
            return {"would": [{"part": p, "path": path} for p, path in targets]}
        ours = record_is_cards(folder, read_card_id(sd, card))
        if ours:
            # Off the record first: a removal that stops shows them as not
            # copied, and the next copy sends them again. Game code of a
            # profile of several versions takes each version's own game.ini;
            # a single DLC only its own entry. A single version: the card
            # read below finds what it held.
            records = [r for p in parts if p in REMOVE_RECORDS for r in REMOVE_RECORDS[p]]
            if "code" in parts and sd.o2n_profile.versions(d):
                records.append("ini")
            drop_copied(folder, records, keep_title="all" not in parts)
            drop_copied_dlc(folder, [i for k, i in (sd.rm_item(p) or ("", "") for p in parts)
                                     if k == "dlc"])
        count = [0]

        def done(path):
            count[0] += 1
            if count[0] % 25 == 1:
                emit("progress", task="remove", done=count[0], total=0, unit="files",
                     text="Removing")
        targets = sd.remove_game(card, prof["folder"], parts, done=done)
        if ours:
            # The code and data of a removed version, and what is left to
            # remove one by one (state's remove).
            reconcile_copied(sd, card, card.list(sd.ROOT + "/games"), [folder])
        return {"removed": [{"part": p, "path": path} for p, path in targets],
                "files": count[0], "record": ours, "title_note": "all" in parts}
    res = with_card(via, fn)
    res["game"] = folder
    return res


# Parts on this computer: only what the app made. Never the dump, its
# modules or the game's profile.
LOCAL_PARTS = GENERATED_PARTS + ("profile",)
LOCAL_TITLES = {"nsp": "Title (NSP)", "pack": "Shader pack", "work": "Shader work files",
                "movies": "Movie pack"}
PACK_FILES = (["shaders.pack"] + ["shaders.%d.pack" % k for k in range(1, 8)] +
              ["shaders.fix.pack", "shaders.sbuf", "shaders.gsfold", "shaders.uam.json"])


def app_folders(folder):
    """The folders the app writes for a game: its work folder (every
    version's) and its packs in the output folder."""
    out = [os.path.join(work_root(), folder)]
    root = profile_mod().output_root()
    if root:
        out.append(os.path.join(root, "packs", folder))
    return [os.path.realpath(p) for p in out]


def game_versions(folder):
    return profile_mod().versions(os.path.join(games_dir(), folder)) or [None]


def title_work(info):
    """pack-game.py's work folders beside the title and the module dump NSP."""
    return [os.path.join(os.path.dirname(nsp), "work-" + info["folder"] + end)
            for nsp, end in ((nsp_path(info), ""), (module_dump_path(info), "-dump"),
                             (update_path(info), "-update"))]


def title_files(info):
    """What builds of the title, its update and the module dump NSP leave."""
    out = []
    for nsp in (nsp_path(info), update_path(info), module_dump_path(info)):
        out += [nsp, nsp + ".json"]
    return out + [nsp_path(info) + script("pack_game", "pack-game.py").BASE_EXT]


def local_targets(folder, info, parts):
    """[(part, path)] of the app's files for these parts that exist. Each
    path is checked to lie in the app's folders for the game (the title:
    the title file and its .json), and outside the dump."""
    out = []

    def add(part, path):
        if os.path.lexists(path) and all(path != q for _, q in out):
            out.append((part, path))

    versions = game_versions(folder)
    if "nsp" in parts:
        nsp = nsp_path(info)
        if linked(os.path.dirname(nsp)):
            raise Failure("not_ours", "Refusing to remove files through a linked titles directory.")
        add("nsp", nsp)
        add("nsp", nsp + ".json")
    if "pack" in parts:
        for v in versions:
            built = ((read_job_file(folder, v) or {}).get("built") or {}).get("pack")
            dirs = {job_dir(folder, v)}
            if built:
                dirs.add(os.path.dirname(os.path.abspath(built)))
            p = profile_mod().pack_path(folder, v)
            if p:
                dirs.add(os.path.dirname(p))
            for d in sorted(dirs):
                # A pack recorded outside the app's folders now (another
                # output folder since) is left alone.
                if any(os.path.realpath(d) == a or os.path.realpath(d).startswith(a + os.sep)
                       for a in app_folders(folder)):
                    for n in PACK_FILES:
                        add("pack", os.path.join(d, n))
    if "work" in parts:
        for v in versions:
            jd = job_dir(folder, v)
            ex = os.path.join(jd, "extract")
            if any(linked(p) for p in (jd, ex, os.path.join(jd, JOB_FILE))):
                raise Failure("not_ours", "Refusing to remove files through a linked work path.")
            add("work", os.path.join(jd, "build"))
            # The image formats learned from console runs stay
            # (o2n_shbuild.py known_images).
            for n in sorted(os.listdir(ex)) if os.path.isdir(ex) else []:
                if n != "shader-images.txt":
                    add("work", os.path.join(ex, n))
            for n in sorted(os.listdir(jd)) if os.path.isdir(jd) else []:
                if n.startswith(JOB_LOG):
                    add("work", os.path.join(jd, n))
            # The check of a pack chosen by hand, made again when needed.
            add("work", os.path.join(jd, PACK_CHECK_NAME))
    if "movies" in parts:
        for v in versions:
            add("movies", os.path.join(job_dir(folder, v), "movies"))
            p = profile_mod().pack_path(folder, v)
            if p:
                m = os.path.join(os.path.dirname(p), "movies.pack")
                add("movies", m)
                add("movies", m + ".json")
    allowed = app_folders(folder)
    nsp = os.path.realpath(nsp_path(info))
    # dump_paths gives the current folder when no dump is chosen.
    dump = [os.path.realpath(p) for p in dump_paths(info)] \
        if info["local"].get("exefs") else []
    for part, path in out:
        if linked(path) or (part in ("pack", "nsp") and not os.path.isfile(path)):
            raise Failure("not_ours", "Unexpected file type: %s" % path)
        real = os.path.realpath(os.path.dirname(path))
        real = os.path.join(real, os.path.basename(path))
        inside = any(real.startswith(a + os.sep) for a in allowed) or \
            (part == "nsp" and real in (nsp, nsp + ".json"))
        if not inside or any(real == x or real.startswith(x + os.sep) or
                             x.startswith(real + os.sep) for x in dump):
            raise Failure("not_ours", "%s is not a file the app made for this game." % path)
    return out


def local_remove_state(folder, info):
    """The app's files for a game on this computer, by part, that exist."""
    try:
        targets = local_targets(folder, info, GENERATED_PARTS)
    except Failure:
        return []
    return [{"id": part, "title": LOCAL_TITLES[part],
             "paths": [p for x, p in targets if x == part]}
            for part in GENERATED_PARTS if any(x == part for x, _ in targets)]


def remove_local_path(path):
    """Retry Windows read-only files once. Surface sharing violations."""
    def retry(fn, name, exc):
        err = exc[1]
        if (os.name != "nt" or not isinstance(err, PermissionError) or linked(name)
                or os.stat(name).st_nlink != 1 or os.stat(name).st_mode & stat.S_IWRITE):
            raise err
        os.chmod(name, stat.S_IWRITE)
        fn(name)

    try:
        if linked(path):
            raise Failure("not_ours", "Refusing to remove a link: %s" % path)
        if os.path.isdir(path):
            shutil.rmtree(path, onerror=retry)
        else:
            try:
                os.remove(path)
            except PermissionError:
                retry(os.remove, path, sys.exc_info())
    except OSError as e:
        raise Failure("remove_failed", str(e), "Close programs using the files and try again.") from None


def forget_packs(folder, paths):
    """A pack or movie pack chosen that was deleted with these paths is chosen
    no more. Its copy stays on the card: off the record, or the next copy
    would take the movie pack off the card (copy_state "removed") or send the
    game data again without the converted files."""
    for key, record in (("shader_pack", "pack"), ("movie_pack", "movies"),
                        ("pictures", "movies")):
        chosen = version_local(folder).get(key) or ""
        c = os.path.abspath(os.path.expanduser(chosen)) if chosen else ""
        if c and not os.path.exists(c) and \
                any(c == p or c.startswith(p + os.sep) for p in map(os.path.abspath, paths)):
            choose_pack(folder, key, "")
            drop_copied(folder, [record])
            done = read_copied(folder)
            data = done.get("romfs")
            if record == "movies" and isinstance(data, dict) and \
                    isinstance(data.get("stamp"), list):
                data["stamp"] = data["stamp"][0]
                save_copied(folder, done, read_copied_doc(folder).get("card"))


def cmd_remove_local(args):
    """Deletes what the app made for a game on this computer: its title, its
    own shader pack (never one chosen by hand), the shader work files, its
    movie pack, or an explicitly selected user profile. --dry-run: only what would go."""
    dry = "--dry-run" in args
    args = [a for a in args if a != "--dry-run"]
    if len(args) != 2:
        raise Failure("usage", "usage: remove-local <folder> <part>[,<part>...] [--dry-run]; "
                      "parts: %s" % " ".join(LOCAL_PARTS))
    folder = args[0]
    parts = [p for p in args[1].split(",") if p]
    if not parts or any(p not in LOCAL_PARTS for p in parts):
        raise Failure("usage", "Parts: %s." % ", ".join(LOCAL_PARTS))
    profile_dir(folder)
    info = game_info(folder)
    profile = "profile" in parts
    if profile and not removable_profile(folder):
        raise Failure("not_ours", "Only user-added profiles without custom files can be removed.")
    if any(p in parts for p in ("pack", "work", "movies", "profile")) and \
            any(job_running(folder, v) for v in game_versions(folder)):
        raise Failure("job_running", "A build of this game is running.", "Stop it first.")
    targets = local_targets(folder, info, parts) if parts != ["profile"] else []
    if dry:
        if profile:
            targets.append(("profile", profile_dir(folder)))
        return {"would": [{"part": p, "path": path} for p, path in targets], "game": folder}
    gone = []
    for part, path in targets:
        remove_local_path(path)
        gone.append({"part": part, "path": path})
    if "work" in parts:
        # Nothing left to continue: the job keeps only what it built.
        for v in game_versions(folder):
            job = read_job_file(folder, v)
            path = os.path.join(job_dir(folder, v), JOB_FILE)
            if job is None:
                continue
            if job.get("built"):
                with tempfile.NamedTemporaryFile("w", dir=os.path.dirname(path), delete=False) as f:
                    json.dump({"built": job["built"]}, f, indent=1)
                os.replace(f.name, path)
            else:
                remove_local_path(path)
    if profile:
        # Do this last. Never recursively erase a profile directory.
        d = profile_dir(folder)
        if not removable_profile(folder):
            raise Failure("not_ours", "Profile changed during removal.")
        try:
            for name in (COPIED_NAME, "local.ini", "profile.ini"):
                path = os.path.join(d, name)
                if os.path.isfile(path):
                    remove_local_path(path)
            if os.path.isdir(os.path.join(d, "patches")):
                os.rmdir(os.path.join(d, "patches"))
            os.rmdir(d)
        except OSError as e:
            raise Failure("remove_failed", str(e)) from None
        gone.append({"part": "profile", "path": d})
        return {"removed": gone, "game": folder, "profile_removed": True}
    # A pack or movie pack chosen from what went is chosen no more. Its copy
    # stays on the card: off the record, or the next copy would take the
    # movie pack off the card (copy_state "removed").
    removed = [os.path.abspath(x["path"]) for x in gone]
    for key, record in (("shader_pack", "pack"), ("movie_pack", "movies")):
        chosen = version_local(folder).get(key) or ""
        c = os.path.abspath(os.path.expanduser(chosen)) if chosen else ""
        if c and any(c == r or c.startswith(r + os.sep) for r in removed):
            choose_pack(folder, key, "")
            drop_copied(folder, [record])
    return {"removed": gone, "game": folder}


def module_dump_pushes(info, folder):
    """A game's first run with a title of the runtime only: what changed of
    the game but its title, then the module dump NSP in the title's place."""
    try:
        todo = changed_pushes(copy_state(info, folder))
    except Failure:
        todo = []  # nothing else to copy, no title built: the dump NSP alone
    return [p for p in todo if p != "nsp"] + ["dump-nsp"]


# The dump's parts each push takes (check_record).
PUSH_PARTS = {"game": "exefs", "code": "exefs", "romfs": "romfs", "dlc": "dlc"}


def push_check(info, todo, anyway, checked):
    """Checks the dump's parts the pushes in todo take, but those in
    checked, against the profile's record: the parts checked now."""
    kinds = sorted({PUSH_PARTS[p] for p in todo if p in PUSH_PARTS} - set(checked))
    if kinds:
        check_record(info, kinds, anyway)
    return set(checked) | set(kinds)


def push_loose(args, via):
    flags = args[2:]
    if (len(args) < 2 or (args[1] not in PUSH and args[1] != "changed") or
            (flags and (args[1] not in ("romfs", "changed") or
                        flags not in (["--pack-romfs"], ["--loose-romfs"])))):
        raise Failure("usage", "usage: push <folder> <%s|changed> "
                      "[--pack-romfs | --loose-romfs for romfs or changed]" % "|".join(PUSH))
    folder = args[0]
    d = profile_dir(folder)
    info = game_info(folder)
    before = read_copied(folder)
    # The title copied before its file was removed on the card.
    removed_title = read_copied_doc(folder).get("removed_title")
    todo = changed_pushes(copy_state(info, folder), bool(flags)) if args[1] == "changed" else [args[1]]
    if args[1] == "game" and any(p["id"] == "movies" and p["status"] == "removed"
                                 for p in copy_state(info, folder)):
        todo.append("unmovies")
    if any(p in ("game", "code", "romfs", "dlc") for p in todo):
        refuse_wrong_dump(info)

    sent = []

    def fn(sd, card):
        nonlocal todo, before, removed_title, info
        game = sd.read_profile(d)["folder"]
        if not same_card(folder, card_id(sd, card)):
            # Another SD card than the last copy: it gets everything.
            emit("log", level="info", text="Another SD card than the last copy: the record "
                                           "starts over.")
            before = {}
            removed_title = None
            if args[1] == "changed":
                todo = changed_pushes(copy_state(info, folder), bool(flags))
        elif any(reconcile_copied(sd, card, card.list(sd.ROOT + "/games"), [folder])):
            # Parts removed on the console go again; DLC turned on or off
            # there are taken over, and another version started there is
            # switched back.
            info = game_info(folder)
            if args[1] == "changed":
                todo = changed_pushes(copy_state(info, folder), bool(flags))
                if any(p in ("code", "romfs", "dlc") for p in todo):
                    refuse_wrong_dump(info)
        # The parked versions and DLC change with the copy: until it has
        # ended, Remove offers them whole (a copy stopped half way).
        set_card_items(folder, None)
        # What was sent, not found the same on the card already.
        send = card.send

        def counted(local, base, size, part, progress):
            sent.append(part)
            return send(local, base, size, part, progress)
        card.send = counted
        for push in todo:
            if push == "unmovies":
                remove_movies(sd, card, d, folder)
                continue
            # What is here before the copy: a file that changes while it
            # goes (a build ending) then shows as changed since the copy.
            now = copy_now(info, folder)
            extra = {"title": {"icon": title_icon(info)}}
            if push == "romfs":
                extra["romfs"] = push_asset_image(sd, card, d, folder, flags, now["romfs"])
            else:
                getattr(sd, PUSH[push])(card, [d])
            write_copied(folder, now, PUSH_RECORDS[push], extra)
        if info["several_versions"]:
            set_card_version(folder, card_active_version(sd, card, game))
        set_card_items(folder, sd.rm_items(card, game))
        # The settings app goes with every copy (push-game sends it itself):
        # it shows only the rows its own code knows, so one older than the
        # runtime hides new ones. The same file is left alone.
        if "game" not in todo:
            sd.push_settings_app(card)
        return None
    with_card(via, fn)
    # A title that was sent is installed again on the console, unless it is
    # the one copied before (its file removed on the console since).
    title = any("/install/" in p for p in sent)
    old = before.get("title") if isinstance(before.get("title"), dict) else \
        removed_title if isinstance(removed_title, dict) else None
    same = old is not None and old.get("stamp") == copy_now(info, folder).get("title")
    left = [p["id"] for p in copy_state(info, folder) if p["status"] == "missing"]
    return {"pushed": todo, "game": folder, "missing": left, "reinstall": title and not same,
            "settings_app": any(p.rstrip("/").split("/")[-1].startswith("Ounce2NX.nro")
                                for p in sent),
            "first_title": title and old is None,
            # The home menu keeps the old icon until its cache is emptied.
            "icon_changed": title and old is not None and old.get("icon") != title_icon(info)}


def cmd_push(args, via):
    if "--pack-romfs" in args or "--loose-romfs" in args:
        return push_loose(args, via)
    anyway = ANYWAY in args
    args = [a for a in args if a != ANYWAY]
    if len(args) != 2 or (args[1] not in PUSH and args[1] not in ("changed", "module-dump")):
        raise Failure("usage", "usage: push <folder> <%s|changed|module-dump> [%s]" % (
            "|".join(PUSH), ANYWAY))
    folder = args[0]
    d = profile_dir(folder)

    def read_info():
        # A module dump NSP of the runtime only: the game's files go to the
        # card as for such a title, whatever the title itself holds.
        i = game_info(folder)
        return dict(i, packed=False) if args[1] == "module-dump" else i
    info = read_info()
    packed = info["packed"]
    before = read_copied(folder)
    # The title copied before its file was removed on the card.
    removed_title = read_copied_doc(folder).get("removed_title")
    recorded = bool(read_copied_doc(folder))
    if args[1] == "module-dump":
        # The first run of a game that loads modules, from its module dump
        # NSP (one with the game's files is installed, not copied).
        if info["module_dump_packed"]:
            raise Failure("packed", "A module dump with the game files is installed, not copied",
                          "Install it over USB or LAN")
        if not modules_first(info):
            raise Failure("no_module_dump", "This game needs no module dump", "Copy the game")
        ok, why = dump_check(info)
        if not ok:
            raise Failure("no_dump", why, "Choose the game files first")
        if not dump_nsp_state(info, ok, folder)["done"]:
            raise Failure("no_nsp", "The module dump is missing or outdated",
                          "Build the module dump first")
    if args[1] == "module-dump":
        todo = module_dump_pushes(info, folder)
    elif args[1] == "changed":
        todo = changed_pushes(copy_state(info, folder))
    else:
        todo = [args[1]]
    if packed:
        # The title carries the rest: the game goes as its title alone.
        todo = ["nsp" if p == "game" else p for p in todo if p in ("game", "nsp")]
        if args[1] not in ("changed", "game", "nsp"):
            emit("log", level="info", text="The title carries this game's files: nothing to "
                                           "copy for %s." % args[1])
        size = title_too_big(info, folder)
        if "nsp" in todo and size:
            raise Failure("nsp_too_big",
                          "The title is %s, too large for the SD card (4 GiB)" % size_text(size),
                          "Install %s over USB or LAN" % nsp_path(info))
    if args[1] == "game" and not packed and any(
            p["id"] == "movies" and p["status"] == "removed" for p in copy_state(info, folder)):
        todo.append("unmovies")
    # The menu pictures go with the game data. The rest goes without new
    # ones, and so does all for a module dump: its game has not run yet.
    pics = () if args[1] == "module-dump" else ("game", "romfs")
    if any(p in ("game", "code", "romfs", "dlc") for p in todo):
        refuse_wrong_dump(info)
    if any(p in pics for p in todo):
        refuse_old_pictures(info)
    checked = push_check(info, todo, anyway, ())

    sent = []
    # Frame generation's network (opt-in), made before the card is opened: a
    # conversion takes a while. A title with the game's files holds its own.
    fg_pack_file = fg_for_game("This copy") if info["frame_generation"] and not (
        info["packed"] or args[1] == "module-dump") else None

    def fn(sd, card):
        nonlocal todo, before, removed_title, recorded, info
        game = sd.read_profile(d)["folder"]
        if not same_card(folder, card_id(sd, card)):
            # Another SD card than the last copy: it gets everything.
            emit("log", level="info", text="Another SD card than the last copy: the record "
                                           "starts over.")
            before = {}
            removed_title = None
            recorded = False
            if args[1] == "changed":
                todo = changed_pushes(copy_state(info, folder))
            elif args[1] == "module-dump":
                todo = module_dump_pushes(info, folder)
        elif any(reconcile_copied(sd, card, card.list(sd.ROOT + "/games"), [folder])):
            # Parts removed on the console go again; DLC turned on or off
            # there are taken over, and another version started there is
            # switched back.
            info = read_info()
            if args[1] in ("changed", "module-dump"):
                todo = (changed_pushes(copy_state(info, folder)) if args[1] == "changed"
                        else module_dump_pushes(info, folder))
        # Parts that go now as well (to another card, or removed on the
        # console): their dump checked too.
        if any(p in ("game", "code", "romfs", "dlc") for p in todo):
            refuse_wrong_dump(info)
        if any(p in pics for p in todo):
            refuse_old_pictures(info)
        push_check(info, todo, anyway, checked)
        # The parked versions and DLC change with the copy: until it has
        # ended, Remove offers them whole (a copy stopped half way).
        set_card_items(folder, None)
        # What was sent, not found the same on the card already.
        send = card.send

        def counted(local, base, size, part, progress):
            sent.append(part)
            return send(local, base, size, part, progress)
        card.send = counted
        for push in todo:
            if push == "unmovies":
                remove_movies(sd, card, d, folder)
                continue
            if push == "dump-nsp":
                # In the title's place on the card: the title replaces it
                # later, and nothing is left over.
                path = module_dump_path(info)
                stamp = file_stamp(path)
                card.put(path, "%s/install/%s.nsp" % (
                    sd.ROOT, sd.o2n_profile.title_name(info["name"], game)), full=True)
                record_module_dump(folder, info, "copy", stamp)
                continue
            # What is here before the copy: a file that changes while it
            # goes (a build ending) then shows as changed since the copy.
            now = copy_now(info, folder)
            title = title_sent(info)
            files = titles_to_send(info, folder) if push == "nsp" else []
            begin_copied(folder, PUSH_RECORDS[push])
            if files:
                sd.push_titles(card, files, sd.o2n_profile.title_name(info["name"], game))
            else:
                getattr(sd, PUSH[push])(card, [d])
            # Each part's lists as it ends: a later part that stops leaves
            # only its own folders without one.
            card.finish_lists()
            write_copied(folder, now, PUSH_RECORDS[push], {"title": title})
        if info["several_versions"]:
            # The copy parks and restores version folders.
            set_card_version(folder, card_active_version(sd, card, game))
        set_card_items(folder, sd.rm_items(card, game))
        # The settings app goes with every copy (push-game sends it itself):
        # it shows only the rows its own code knows, so one older than the
        # runtime hides new ones. The same file is left alone. A title with
        # the game's files installs its own.
        if "game" not in todo and not packed:
            sd.push_settings_app(card)
        if not packed:
            # A packed title's mark (pack-game.py PACKED_NAME): the settings
            # apps would take the game's files for being in its title.
            for name in (PACKED_MARK, PACKED_DLC_OFF):
                mark = "%s/games/%s/%s" % (sd.ROOT, game, name)
                if card.size(mark) is not None and card.remove(mark):
                    emit("log", level="info", text="Removed %s: the game's files are on the SD "
                                                   "card now, not in its title." % mark)
        if fg_pack_file and fg_pack_file != "failed":
            sd.cmd_push_fg_pack(card, [fg_pack_file])
        return None
    with_card(via, fn)
    # A title that was sent is installed again on the console, unless it is
    # the one copied before (its file removed on the console since).
    # Of the same title ID: the module dump NSP installed for the game's
    # first run (title_before).
    dump_rec = before.get(MODULE_DUMP) if isinstance(before.get(MODULE_DUMP), dict) else None
    old = before.get("title") if isinstance(before.get("title"), dict) else \
        removed_title if isinstance(removed_title, dict) else dump_rec
    # After an uninstall the same NSP is still in install/: not sent, but to
    # install again. Without a record nothing says it was uninstalled.
    title = any("/install/" in p for p in sent) or \
        (recorded and old is None and any("title" in PUSH_RECORDS.get(p, ()) for p in todo))
    if args[1] == "module-dump":
        same = dump_rec is not None and \
            dump_rec.get("stamp") == file_stamp(module_dump_path(info))
    else:
        same = old is not None and old.get("stamp") == copy_now(info, folder).get("title")
        if title:
            forget_module_dump(folder)
    left = [p["id"] for p in copy_state(info, folder) if p["status"] == "missing"]
    return {"pushed": todo, "game": folder, "missing": left, "reinstall": title and not same,
            "module_dump": args[1] == "module-dump",
            "settings_app": any(p.rstrip("/").split("/")[-1].startswith("Ounce2NX.nro")
                                for p in sent),
            # Frame generation's network: None (no Lossless.dll chosen),
            # "failed" (not made), "copied", "same" (the card had it).
            "network_pack": None if fg_pack_file is None else "failed"
            if fg_pack_file == "failed" else "copied"
            if any(p.rstrip("/").split("/")[-1].startswith(FG_PACK_NAME) for p in sent)
            else "same",
            "first_title": title and old is None,
            # The home menu keeps the old icon until its cache is emptied.
            "icon_changed": title and old is not None and old.get("icon") != title_icon(info)}


PULL = {"modules": "cmd_pull_modules"}


def cmd_pull_logs(args, via):
    """The runtime's logs and the system's crash reports for these games, into
    private/logs/<time> of the checkout (sdftp.py pull-logs): each game's in
    its folder's name, the shared logs of older titles at the top. "files":
    the paths under "dir"."""
    dest = os.path.join(REPO, "private", "logs", time.strftime("%Y%m%d-%H%M%S"))

    def fn(sd, card):
        sd.cmd_pull_logs(card, [dest])
        names = sorted(os.path.relpath(os.path.join(r, n), dest)
                       for r, _, ns in os.walk(dest) for n in ns)
        return {"dir": dest, "files": names}
    return with_card(via, fn)


def cmd_pull(args, via):
    if len(args) != 2 or args[1] not in PULL:
        raise Failure("usage", "usage: pull <folder> <%s>" % "|".join(PULL))
    d = profile_dir(args[0])
    info = game_info(args[0])
    ok, why = dump_check(info) if args[1] == "modules" else (True, "")
    if not ok:
        raise Failure("no_dump", why, "Choose the game files first")

    def fn(sd, card):
        count = None
        if args[1] == "modules":
            src = "%s/games/%s/%s" % (sd.ROOT, sd.read_profile(d)["folder"], sd.MODULE_DIR)
            fix = ("Install the module dump and start the game. Fetch again once it says the "
                   "modules are saved")
            if not any(n.endswith(".nro") for n in card.list(src)):
                raise Failure("no_modules_yet",
                              "The console has no saved modules yet", fix)
            count = sd.pull_modules(card, d)
            if not count:  # a profile of several updates: another update's only
                raise Failure("no_modules_yet",
                              "The console has no saved modules of this version yet", fix)
        else:
            getattr(sd, PULL[args[1]])(card, [d])
        return {"pulled": args[1], "game": args[0], "count": count,
                "dir": dump_paths(info)[2] if args[1] == "modules" else None}
    res = with_card(via, fn)
    if args[1] == "modules" and not modules_first(game_info(args[0])):
        # The modules are here: the module dump NSP is of no more use (a
        # packed one is as large as the game).
        res["removed"] = drop_module_dump(info)
        for p in res["removed"]:
            emit("log", level="info", text="Deleted %s: the modules are fetched." % p)
    return res


def cmd_push_settings(_args, via):
    nro = os.path.join(REPO, "build", "Ounce2NX.nro")
    if not os.path.isfile(nro):
        raise Failure("no_settings_app", "The settings app is not built (%s)" % nro,
                      fix_for("settings_app"))
    def fn(sd, card):
        sd.cmd_push_settings(card, [])
        return {"pushed": "settings"}
    return with_card(via, fn)


def cmd_push_keys(_args, via):
    ok, detail, path = keys_check()
    if not ok:
        raise Failure("no_keys", detail or "No console keys chosen", fix_for("keys"))
    def fn(sd, card):
        sd.cmd_push_keys(card, [path])
        return {"pushed": "keys"}
    return with_card(via, fn)


# --- installing from this computer ---------------------------------------
# A packed title goes straight into the console, open at Ounce2NX's Install a
# title or at Awoo Installer or Tinfoil (scripts/o2n_nspinstall.py), over USB
# or the network, not through the SD card: no room taken there, and no FAT32 limit.

INSTALL_WAYS = ("usb", "mtp", "lan")


class InstallProgress:
    """o2n_nspinstall's progress as progress lines: at most four a second,
    and every change of its text and the last byte at once. Once the bytes
    have flowed for FIRST seconds, each line adds "eta" and "left": the
    rest at the speed of the last WINDOW seconds (the console's install
    sets it, and a network's can change)."""

    FIRST = 5.0
    WINDOW = 20.0

    def __init__(self, clock=time.time):
        self.last, self.text = 0.0, None
        self.clock = clock
        self.samples = []  # (time, bytes) of the last WINDOW seconds and one before

    def eta(self, now, done, total):
        """Seconds left, or None while it cannot be judged."""
        if done <= 0 or done >= total:
            return None
        s = self.samples
        if s and done < s[-1][1]:
            s.clear()  # read again from an earlier byte: judged anew
        if not s or now - s[-1][0] >= 0.25:  # at most four a second kept
            s.append((now, done))
            while len(s) > 2 and now - s[1][0] >= self.WINDOW:
                s.pop(0)
        t0, d0 = s[0]
        if now - t0 < self.FIRST or done <= d0:
            return None
        return (total - done) * (now - t0) / (done - d0)

    def __call__(self, done, total, text):
        now = self.clock()
        secs = self.eta(now, done, total)
        if now - self.last < 0.25 and text == self.text and done < total:
            return
        self.last, self.text = now, text
        extra = {} if secs is None else {"eta": int(secs), "left": time_left_text(secs)}
        emit("progress", task="install", done=done, total=total, unit="bytes", text=text,
             **extra)


def cmd_install(args):
    if len(args) not in (2, 3) or args[1] not in INSTALL_WAYS or (
            len(args) == 3 and args[2] not in ("module-dump", "full")):
        raise Failure("usage", "usage: install <folder> <%s> [module-dump | full]" %
                      "|".join(INSTALL_WAYS))
    folder, way = args[:2]
    dump = args[2:] == ["module-dump"]
    info = game_info(folder)
    if not info["module_dump_packed" if dump else "packed"]:
        raise Failure("not_packed", "This title's game files go to the SD card: it is copied, "
                                    "not installed",
                      "Copy it, or build it with the game files")
    if dump:
        if not modules_first(info):
            raise Failure("no_module_dump", "This game needs no module dump", "Install the title")
        nsps = [module_dump_path(info)]
        if not os.path.isfile(nsps[0]):
            raise Failure("no_nsp", "The module dump is not built",
                          "Build the module dump first")
        st = dump_nsp_state(info, dump_check(info)[0], folder)
        if not st["done"]:
            raise Failure("nsp_stale", st["detail"].split("\n", 1)[0],
                          "Build the module dump again")
    else:
        nsps = titles_to_send(info, folder, args[2:] == ["full"])
        if not os.path.isfile(nsps[0]):
            raise Failure("no_nsp", "The title is not built", "Build the title first")
        done, detail, _ = nsp_state(info, dump_check(info)[0])
        if not done:
            raise Failure("nsp_stale", detail.split("\n", 1)[0], "Build the title again")
    host = install_host(way)
    # What is here before it goes: a title rebuilt meanwhile shows as
    # changed since.
    now = copy_now(info, folder)
    dump_stamp = file_stamp(nsps[0]) if dump else None
    icon, title = title_icon(info), title_sent(info)
    old = title_before(folder)
    try:
        res = send_nsps(nsps, way, host)
    except Failure as e:
        if e.code == "console" and not dump:
            # A failed install can leave the installed build uncertain.
            forget_build(folder)
        raise
    recorded = went(res)
    if not recorded and not dump:
        forget_build(folder)
    used = res.way if res.way in INSTALL_WAYS else way
    if recorded and dump:
        record_module_dump(folder, info, used, dump_stamp)
    elif recorded:
        write_copied(folder, now, ("title",), {"title": dict(title, installed=used)})
        forget_module_dump(folder)
    return dict(sent_result(res, used), game=folder, recorded=recorded, module_dump=dump,
                first_title=recorded and not isinstance(old, dict),
                # The home menu keeps the old icon until its cache is emptied.
                icon_changed=recorded and isinstance(old, dict) and old.get("icon") != icon)


def install_host(way):
    """The console's address for an install over LAN; None over USB."""
    if way != "lan":
        return None
    host = os.environ.get("O2N_FTP_HOST") or os.environ.get("O2N_DEVICE_IP")
    if not host:
        raise Failure("no_console_address", "The console's address is not set",
                      "Enter it on the Console page")
    return host


def send_nsps(nsps, way, host):
    """Sends the NSPs to the console, open at an installer, and says how it
    ended: o2n_nspinstall's Result."""
    ni = script("o2n_nspinstall", "o2n_nspinstall.py")
    cancel = threading.Event()
    # The front end's Stop (SIGTERM to the process group) ends the session
    # cleanly: the console's USB interface released, the server closed.
    caught = {}
    for name in ("SIGTERM", "SIGINT"):
        sig = getattr(signal, name, None)
        if sig is not None:
            try:
                caught[sig] = signal.signal(sig, lambda *_: cancel.set())
            except (ValueError, OSError):  # not the main thread
                pass

    def log(text):
        emit("log", level="info", text=redact(text))
    try:
        if way == "usb":
            res = ni.install_usb(nsps, progress=InstallProgress(), log=log, cancel=cancel,
                                 mtp_fallback=True, repo=REPO)
        elif way == "mtp":
            res = ni.install_mtp(nsps, progress=InstallProgress(), log=log, cancel=cancel,
                                 repo=REPO)
        else:
            res = ni.install_lan(nsps, host, progress=InstallProgress(), log=log, cancel=cancel)
    except ni.InstallError as e:
        raise Failure(e.code, redact(e.text), redact(e.fix))
    finally:
        for sig, h in caught.items():
            signal.signal(sig, h if h is not None else signal.SIG_DFL)
    if res.ended == "cancel":
        raise Failure("stopped", "Stopped")
    if res.ended == "exit":
        emit("log", level="info", text="The console said the install worked.")
    elif res.complete:
        emit("log", level="info", text="The console read the whole title and said it is done: "
                                       "it shows whether the install worked.")
    else:
        emit("log", level="warn", text="The console said it is done after reading %d %% of the "
                                       "title: it shows why." % (100 * res.sent // res.size))
    return res


def went(res):
    """Only an explicit successful completion confirms installation."""
    return res.ended == "exit"


def sent_result(res, way):
    return {"installed": way, "ended": res.ended, "complete": res.complete, "sent": res.sent,
            "size": res.size}


def check_nsp(path):
    """Refuses what no console can install before one waits for it: another
    kind of file, and one that a copy cut short."""
    if not os.path.isfile(path):
        raise Failure("no_nsp", "The file is not there", "Choose it again")
    bad = Failure("bad_nsp", "The file is not an NSP", "Choose another one")
    try:
        size = os.path.getsize(path)
        with open(path, "rb") as f:
            head = f.read(16)
            if len(head) < 16 or head[:4] != b"PFS0":
                raise bad
            count, names = struct.unpack_from("<II", head, 4)
            if not 0 < count <= 4096 or not 0 < names <= 1 << 20:
                raise bad
            table = f.read(24 * count)
    except OSError as e:
        raise Failure("no_nsp", "The file cannot be read (%s)" % (e.strerror or e),
                      "Choose it again")
    if len(table) == 24 * count:
        data = 16 + 24 * count + names
        ends = [sum(struct.unpack_from("<QQ", table, 24 * i)) for i in range(count)]
        if data + max(ends) <= size:
            return
    raise Failure("bad_nsp", "The file is not complete", "Copy it here again")


def title_of(path):
    """(the game, its NSP) when the file is a title built here (its update and
    its module dump NSP too), or None."""
    for info in cmd_games(())["games"]:
        if "error" in info:
            continue
        for nsp in (nsp_path(info), update_path(info), module_dump_path(info)):
            if os.path.isfile(nsp) and os.path.samefile(nsp, path):
                return info, nsp
    return None


def cmd_install_file(args):
    if len(args) != 2 or args[1] not in INSTALL_WAYS:
        raise Failure("usage", "usage: install-file <file.nsp> <%s>" % "|".join(INSTALL_WAYS))
    path, way = os.path.abspath(os.path.expanduser(args[0])), args[1]
    check_nsp(path)
    host = install_host(way)
    # From before it goes, as in cmd_install.
    own, stamp = title_of(path), file_stamp(path)
    try:
        res = send_nsps([path], way, host)
    except Failure as e:
        if e.code == "console" and own and own[1] != module_dump_path(own[0]):
            forget_build(own[0]["folder"])
        raise
    recorded = bool(own) and went(res)
    if own and not recorded and own[1] != module_dump_path(own[0]):
        forget_build(own[0]["folder"])
    used = res.way if res.way in INSTALL_WAYS else way
    if recorded:
        info, nsp = own
        if nsp == module_dump_path(info):
            record_module_dump(info["folder"], info, used, stamp)
        else:
            write_copied(info["folder"], {"title": stamp}, ("title",),
                         {"title": dict(title_sent(info, nsp), installed=used)})
            forget_module_dump(info["folder"])
    return dict(sent_result(res, used), file=path, game=own[0]["folder"] if own else None,
                recorded=recorded)


# --- frame generation's network (opt-in) --------------------------------

# Frame generation needs a network that only Lossless Scaling's Lossless.dll
# holds; Ounce2NX carries nothing of it. A player who owns Lossless Scaling
# names their own copy (O2N_FG_DLL; the desktop app's Frame generation step,
# there for a game whose profile offers it). The engine then makes limitlessnx-network.pack from it on this
# computer with the checkout's third_party/limitlessnx/tools/lsfg_convert.py
# (O2N_FG_CONVERT in tests), in <work>/framegen/. A title with the game's
# files holds it; for one of the runtime only the copy to the card takes it
# along. Without O2N_FG_DLL nothing here runs.
FG_PACK_NAME = "limitlessnx-network.pack"
# The Lossless Scaling versions whose Lossless.dll the converter takes: one
# for each shader set in third_party/limitlessnx/tools/lsfg_convert/known.py.
FG_VERSIONS = ("3.2.2", "3.3")


def fg_dll():
    """The Lossless.dll the player named, or "" (no network wanted)."""
    v = profile_mod().user_path(os.environ.get("O2N_FG_DLL", ""))
    return os.path.abspath(v) if v else ""


def fg_converter():
    return os.environ.get("O2N_FG_CONVERT") or os.path.join(
        REPO, "third_party", "limitlessnx", "tools", "lsfg_convert.py")


def fg_pack():
    return os.path.join(work_root(), "framegen", FG_PACK_NAME)


def fg_record():
    """What the pack was made from: {"dll_sha256": ...}."""
    return os.path.join(work_root(), "framegen", "made.json")


def file_sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def fg_pack_current(pack):
    """Whether this checkout's converter takes the pack as its own: the
    runtime's network version and the very modules it makes (--info)."""
    try:
        r = subprocess.run([sys.executable, "-I", fg_converter(), "--info", pack], cwd=REPO,
                           stdin=subprocess.DEVNULL, capture_output=True, text=True,
                           errors="replace", timeout=120)
    except (OSError, subprocess.SubprocessError):
        return False
    return r.returncode == 0


def fg_state():
    """Where frame generation's network stands. state: off (no Lossless.dll
    named), no_dll (the file named is not there), missing (no pack made
    yet), stale (made from another file, or for another runtime: an update
    of Ounce2NX), ready. versions: the Lossless Scaling versions supported."""
    dll = fg_dll()
    out = {"dll": dll or None, "pack": None, "bytes": 0, "versions": list(FG_VERSIONS)}
    if not dll:
        out["state"] = "off"
    elif not os.path.isfile(dll):
        out["state"] = "no_dll"
    elif not os.path.isfile(fg_pack()):
        out["state"] = "missing"
    else:
        try:
            with open(fg_record()) as f:
                rec = json.load(f)
        except (OSError, ValueError):
            rec = {}
        out["pack"], out["bytes"] = fg_pack(), os.path.getsize(fg_pack())
        same = isinstance(rec, dict) and rec.get("dll_sha256") == file_sha256(dll)
        out["state"] = "ready" if same and fg_pack_current(fg_pack()) else "stale"
    return out


def fg_make():
    """The pack made from the named Lossless.dll unless it is ready: the
    state after, with made (True: made now)."""
    st = fg_state()
    if st["state"] == "off":
        raise Failure("fg_off", "No Lossless.dll is chosen",
                      fix_for("fg_dll"))
    if st["state"] == "no_dll":
        raise Failure("fg_no_dll", "Lossless.dll is not there any more: %s" % st["dll"],
                      fix_for("fg_dll"))
    if st["state"] == "ready":
        st["made"] = False
        return st
    dll, pack = st["dll"], fg_pack()
    os.makedirs(os.path.dirname(pack), exist_ok=True)
    # A stale one goes first: when making it fails, nothing takes it along.
    with contextlib.suppress(FileNotFoundError):
        os.remove(pack)
    tmp = pack + ".new"
    want = file_sha256(dll)
    emit("progress", task="fg", done=0, total=0, unit="steps",
         text="Making the frame generation shaders")
    tail = []
    try:
        p = subprocess.Popen([sys.executable, "-I", "-u", fg_converter(), "--dll", dll,
                              "--out", tmp], cwd=REPO, stdin=subprocess.DEVNULL,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                             errors="replace")
        for line in p.stdout:
            line = redact(line.rstrip())
            if line:
                emit("log", level="info", text=line)
                tail = (tail + [line])[-20:]
        rc = p.wait()
    except OSError as e:
        rc, tail = 1, ["lsfg_convert: %s" % e]
    if rc or not os.path.isfile(tmp) or not fg_pack_current(tmp):
        with contextlib.suppress(OSError):
            os.remove(tmp)
        why = next((l for l in reversed(tail) if l.startswith("lsfg_convert: ")), None)
        why = why[len("lsfg_convert: "):] if why else (tail or ["exit %d" % rc])[-1]
        # The converter's words for a file it cannot use: another version's
        # Lossless.dll, or no Lossless.dll at all.
        if any(w in why for w in ("shader set", "not a Windows DLL", "no resource")):
            raise Failure("fg_version", "This Lossless.dll is not supported",
                          "Choose the one from Lossless Scaling " + " or ".join(FG_VERSIONS))
        raise Failure("fg_convert", "The frame generation shaders could not be made from %s: %s" %
                      (os.path.basename(dll), why), fix_for("fg_convert"))
    replace_file(tmp, pack)
    with open(fg_record() + ".new", "w") as f:
        json.dump({"dll_sha256": want}, f)
    replace_file(fg_record() + ".new", fg_record())
    st = fg_state()
    st["made"] = True
    return st


def cmd_fg_state(args):
    if args:
        raise Failure("usage", "usage: fg-state")
    return fg_state()


def cmd_fg_pack(args):
    if args == ["--forget"]:
        for p in (fg_pack(), fg_pack() + ".new", fg_record()):
            with contextlib.suppress(FileNotFoundError):
                os.remove(p)
        return fg_state()
    if args:
        raise Failure("usage", "usage: fg-pack [--forget]")
    return fg_make()


def fg_held(info):
    """The network a title of the game gets now, for its record: the pack's
    path, "" without a Lossless.dll named, None when that cannot be said (the
    file named or the pack is not there: the title keeps what it holds)."""
    dll = fg_dll()
    if not info["frame_generation"] or not dll:
        return "" if info["frame_generation"] else None
    return fg_pack() if os.path.isfile(dll) and os.path.isfile(fg_pack()) else None


def fg_for_game(what):
    """Before a copy or a title (what): the pack to take along (made first
    when it is missing or stale), None without a Lossless.dll named, or
    "failed" (warned)."""
    if not fg_dll():
        return None
    try:
        return fg_make()["pack"]
    except Failure as e:
        emit("log", level="warn", text="%s: %s goes without frame generation" %
             (e.text.rstrip("."), what[0].lower() + what[1:]))
        return "failed"


# --- main ---------------------------------------------------------------

FROM_ENV_FILE = set()


def load_env_file(repo):
    """The checkout's .env (scripts/env.sh reads it too): its keys where the
    environment has none, so the front end's own settings win."""
    try:
        with open(os.path.join(repo, ".env")) as f:
            text = f.read()
    except OSError:
        return
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("export "):
            line = line[7:].strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = [x.strip() for x in line.split("=", 1)]
        if len(v) >= 2 and v[0] == v[-1] and v[0] in "'\"":
            v = v[1:-1]
        if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", k) and k not in os.environ:
            os.environ[k] = os.path.expanduser(os.path.expandvars(v))
            FROM_ENV_FILE.add(k)


COMMANDS = {
    "audit-assets": cmd_audit_assets, "slim-assets": cmd_slim_assets,
    "hello": lambda a: {},
    "doctor": lambda a: {"checks": doctor_checks(), "platform": platform_name()},
    "games": cmd_games,
    "state": cmd_state,
    "set-local": cmd_set_local,
    "build-nsp": cmd_build_nsp,
    "build-app": cmd_build_app,
    "movies": cmd_movies,
    "movies-check": cmd_movies_check,
    "nup-info": cmd_nup_info,
    "nup": cmd_nup,
    "dump-root": cmd_dump_root,
    "new-game": cmd_new_game,
    "adopt-local": cmd_adopt_local,
    "setup-python": cmd_setup_python,
    "shaders": cmd_shaders,
    "job-run": cmd_job_run,
    "job-status": cmd_job_status,
    "job-watch": cmd_job_watch,
    "job-stop": cmd_job_stop,
    "remove-local": cmd_remove_local,
    "install": cmd_install,
    "install-file": cmd_install_file,
    "dump-check": cmd_dump_check,
    "dump-record": cmd_dump_record,
    "fg-state": cmd_fg_state,
    "fg-pack": cmd_fg_pack,
}
CARD_COMMANDS = {"card": cmd_card, "push": cmd_push, "pull": cmd_pull,
                 "pull-logs": cmd_pull_logs, "push-settings": cmd_push_settings,
                 "push-keys": cmd_push_keys,
                 "remove": cmd_remove}


# Work that may go on for long without a touch of the computer.
LONG = {"build-nsp", "build-app", "movies", "nup", "job-run", "install", "dump-check", "push",
        "pull", "remove"}


def stay_awake():
    """Keeps a Mac from going to sleep on its own while this process runs."""
    if sys.platform == "darwin":
        try:
            subprocess.Popen(["/usr/bin/caffeinate", "-i", "-w", str(os.getpid())],
                             stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL)
        except OSError:
            pass


def take(args, opt):
    if opt in args:
        i = args.index(opt)
        if i + 1 >= len(args):
            raise Failure("usage", "%s needs a value" % opt)
        v = args[i + 1]
        return args[:i] + args[i + 2:], v
    return args, None


def main(argv):
    global REPO
    ok = False
    try:
        args, repo = take(list(argv), "--repo")
        args, via = take(args, "--via")
        if repo:
            REPO = os.path.abspath(repo)
        # As from scripts/env.sh in the checkout: relative paths in .env and
        # the scripts' own defaults are the checkout's.
        os.chdir(REPO)
        if os.path.isdir(os.path.join(REPO, ".o2n-toolkit-transaction")):
            spec = importlib.util.spec_from_file_location("o2n_fetch_recovery",
                                                          os.path.join(HERE, "o2n_fetch.py"))
            fetch = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(fetch)
            fetch.recover_toolkit(REPO)
        os.environ.setdefault("O2N_ROOT", REPO)
        load_env_file(REPO)
        if via:
            # The way the front end chose, for the checks as for the copies.
            os.environ["O2N_VIA"] = via
        emit("hello", protocol=PROTOCOL, new_game=True, engine="o2n-engine", repo=REPO,
             commit=git_commit(REPO), source=checkout_source(REPO),
             version=runtime_version(), platform=platform_name())
        if not args or (args[0] not in COMMANDS and args[0] not in CARD_COMMANDS):
            raise Failure("usage", "commands: " + ", ".join(list(COMMANDS) + list(CARD_COMMANDS)))
        if args[0] in LONG:
            stay_awake()
        if args[0] in COMMANDS:
            data = COMMANDS[args[0]](args[1:])
        else:
            data = CARD_COMMANDS[args[0]](args[1:], via)
        emit("result", data=data)
        ok = True
    except Failure as e:
        emit("error", code=e.code, text=e.text, fix=e.fix)
    except KeyboardInterrupt:
        emit("error", code="stopped", text="stopped", fix="")
    except SystemExit as e:  # a script's die(): its words went to stderr
        emit("error", code="step_failed", text="The step stopped (exit %s)" % e.code,
             fix="See Activity for details")
    except Exception as e:  # a bug: say where, keep the protocol
        import traceback
        emit("error", code="internal", text=redact("%s: %s" % (type(e).__name__, e)),
             fix=redact(traceback.format_exc(limit=4)))
    emit("end", ok=ok)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
