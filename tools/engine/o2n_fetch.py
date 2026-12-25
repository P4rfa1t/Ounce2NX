#!/usr/bin/env python3
"""Downloads an Ounce2NX checkout and its prebuilt tools from GitHub, for the
desktop app. It ships with the app (next to the executable, in engine/) and
never runs from a checkout: it is what makes one. Only Python's standard
library is used.

It answers in the engine's JSON lines (o2n_engine.py): hello first, end last,
log / progress / result / error between.

usage: o2n_fetch.py <command> [args]

  hello
  repo <owner/repo>                 the repository: its default branch and its
                                    releases (tag, name, date, and whether the
                                    release has prebuilt tools for this system)
  source <owner/repo> <ref> <dir>   the checkout of <ref> (a tag or a branch):
                                    the ref is resolved to a commit first, the
                                    archive of that commit is downloaded and
                                    must name it, and it is unpacked to
                                    <dir>/<repo>-<commit>; .o2n-source.json
                                    there records owner, repo, ref and commit
  toolkit <checkout>                the prebuilt tools of the checkout's release
                                    (its ref must be a release tag) for this
                                    system, checked against the release's
                                    SHA256SUMS and the toolkit's manifest
                                    (the checkout's commit, a hash per file)
  bundled <payload> <dir>           what the app carries (the AppImage's
                                    payload: payload.json, the source archive
                                    of its commit, the prebuilt tools and a
                                    Python with the extractor's packages),
                                    checked against payload.json, installed
                                    below <dir>: python/<name> and
                                    checkouts/<repo>-<commit> with its tools

Nothing is written outside <dir> or the checkout: archives are unpacked into
a temporary folder there and renamed into place. A name that leaves the
folder, an absolute name, a link and a target that exists are refused.

Environment (tests): O2N_GITHUB_API (default https://api.github.com) and
O2N_GITHUB_CODELOAD (default https://codeload.github.com).
"""

import contextlib
import hashlib
import http.client
import json
import os
import platform
import re
import shutil
import signal
import stat
import sys
import tempfile
import time
import urllib.error
import urllib.request
import zipfile

PROTOCOL = "1.1"
VERSION = "1.1"
UA = "Ounce2NX-desktop"  # a generic client name: no user or machine details
SOURCE_FILE = ".o2n-source.json"
PAYLOAD_FILE = "payload.json"  # what an app that carries its own version holds
TOOLKIT_FILE = os.path.join("external", "toolkit.json")
TOOLKIT_CRITICAL = ("build/o2n-game.nso", "build/Ounce2NX.nro")
# What a toolkit may put into a checkout.
TOOLKIT_DIRS = ("build/", "external/bin/", "external/xlate/")
MAX_ENTRIES = 100000
MAX_UNPACKED = 4 << 30
CHUNK = 1 << 16
try:  # UTF-8 lines whatever the system's code page
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except (AttributeError, ValueError):
    pass
OUT = sys.stdout


def api_base():
    return os.environ.get("O2N_GITHUB_API", "https://api.github.com").rstrip("/")


def codeload_base():
    return os.environ.get("O2N_GITHUB_CODELOAD", "https://codeload.github.com").rstrip("/")


def emit(kind, **fields):
    OUT.write(json.dumps(dict({"t": kind}, **fields), ensure_ascii=False) + "\n")
    OUT.flush()


class Failure(Exception):
    def __init__(self, code, text, fix=""):
        super().__init__(text)
        self.code, self.text, self.fix = code, text, fix


def system_tag():
    """(os, arch) as the toolkit's asset names spell them."""
    if sys.platform.startswith("linux"):
        osn = "linux"
    elif sys.platform == "win32":
        osn = "windows"
    elif sys.platform == "darwin":
        osn = "macos"
    else:
        osn = sys.platform
    m = platform.machine().lower()
    arch = {"amd64": "x86_64", "x64": "x86_64", "aarch64": "arm64"}.get(m, m)
    return osn, arch


def toolkit_asset():
    osn, arch = system_tag()
    return "ounce2nx-toolkit-%s-%s.zip" % (osn, arch)


def check_repo_name(name):
    if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", name or "") or ".." in name:
        raise Failure("usage", "%r is not a GitHub repository (owner/name)." % name)
    return name.split("/", 1)


# --- HTTP -------------------------------------------------------------------

def request(url, accept="application/vnd.github+json"):
    req = urllib.request.Request(url, headers={"User-Agent": UA, "Accept": accept})
    try:
        return urllib.request.urlopen(req, timeout=60)
    except urllib.error.HTTPError as e:
        remaining = e.headers.get("X-RateLimit-Remaining") if e.headers else None
        if e.code in (403, 429) and remaining == "0":
            reset = e.headers.get("X-RateLimit-Reset")
            when = time.strftime("%H:%M", time.localtime(int(reset))) if reset and \
                reset.isdigit() else "an hour"
            raise Failure("rate_limited", "GitHub's download limit is reached.",
                          "Try again after %s." % when)
        if e.code == 404:
            raise Failure("not_found", "Not found on GitHub: %s." % url.split("?")[0],
                          "For a private repository, choose a local folder with a clone.")
        raise Failure("http_error", "GitHub answered %d for %s." % (e.code, url.split("?")[0]))
    except urllib.error.URLError as e:
        raise Failure("network", "GitHub could not be reached (%s)." % e.reason,
                      "Check the network connection.")
    except OSError as e:
        raise Failure("network", "GitHub could not be reached (%s)." % e,
                      "Check the network connection.")


def get_json(path):
    with request(api_base() + path) as r:
        try:
            return json.loads(r.read().decode("utf-8"))
        except ValueError:
            raise Failure("bad_answer", "GitHub's answer for %s was not JSON." % path)


def download(url, dest, task, text):
    """Streams url to dest; (size, sha256). A cut-off download is refused."""
    h = hashlib.sha256()
    done, last = 0, 0.0
    with request(url, accept="application/octet-stream") as r, open(dest, "wb") as f:
        total = r.headers.get("Content-Length")
        total = int(total) if total and total.isdigit() else 0
        while True:
            try:
                chunk = r.read(CHUNK)
            except (OSError, ValueError, http.client.HTTPException) as e:
                raise Failure("incomplete", "The download of %s broke off (%s)." % (text, e),
                              "Try again.")
            if not chunk:
                break
            f.write(chunk)
            h.update(chunk)
            done += len(chunk)
            now = time.time()
            if now - last >= 0.25:
                last = now
                emit("progress", task=task, done=done, total=total, unit="bytes", text=text)
    if total and done != total:
        raise Failure("incomplete", "The download of %s broke off (%d of %d bytes)." % (
            text, done, total), "Try again.")
    emit("progress", task=task, done=done, total=total or done, unit="bytes", text=text)
    return done, h.hexdigest()


# --- archives -----------------------------------------------------------------

def safe_name(name):
    """The entry's path parts, or a Failure when it would leave the folder."""
    if "\0" in name or "\\" in name:
        raise Failure("unsafe_archive", "The archive holds a strange name: %r." % name)
    if name.startswith("/") or re.match(r"^[A-Za-z]:", name):
        raise Failure("unsafe_archive", "The archive holds an absolute name: %r." % name)
    parts = [p for p in name.split("/") if p not in ("", ".")]
    if any(p == ".." for p in parts):
        raise Failure("unsafe_archive", "The archive holds a name that leaves its folder: "
                      "%r." % name)
    return parts


def is_link(info):
    return stat.S_ISLNK(info.external_attr >> 16)


def check_entries(zf):
    infos = zf.infolist()
    if len(infos) > MAX_ENTRIES:
        raise Failure("unsafe_archive", "The archive holds %d entries." % len(infos))
    if sum(i.file_size for i in infos) > MAX_UNPACKED:
        raise Failure("unsafe_archive", "The archive unpacks to more than %d GiB." % (
            MAX_UNPACKED >> 30))
    for i in infos:
        safe_name(i.filename)
        if is_link(i):
            raise Failure("unsafe_archive", "The archive holds a link: %r." % i.filename)
    return infos


def unpack(zf, infos, into, strip=0):
    """Unpacks the checked entries below `into`, dropping `strip` leading parts."""
    for i in infos:
        parts = safe_name(i.filename)[strip:]
        if not parts:
            continue
        target = os.path.join(into, *parts)
        if i.is_dir():
            os.makedirs(target, exist_ok=True)
            continue
        os.makedirs(os.path.dirname(target), exist_ok=True)
        with zf.open(i) as src, open(target, "xb") as dst:
            shutil.copyfileobj(src, dst, CHUNK)
        mode = (i.external_attr >> 16) & 0o777
        if os.name != "nt":
            os.chmod(target, 0o755 if mode & 0o111 else 0o644)


def settle(move, src, dst, waits=(0.1, 0.2, 0.5, 1, 2, 3, 3), nt=os.name == "nt"):
    """move(src, dst), os.rename or os.replace. Windows refuses it while a
    virus scanner still reads what was just written: tried again there."""
    for wait in waits:
        try:
            return move(src, dst)
        except PermissionError:
            if not nt:
                raise
            time.sleep(wait)
    return move(src, dst)


def work_folder(prefix, parent, nt=os.name == "nt"):
    """A new folder in `parent`, where files wait for their move into place.
    On Windows a file keeps its rights in a move, and tempfile.mkdtemp's are
    for the folder's owner alone: the administrators, when the app was started
    as one, and the user's next start could not open what it installed. There
    it gets the rights of `parent`."""
    if not nt:
        return tempfile.mkdtemp(prefix=prefix, dir=parent)
    while True:
        path = os.path.join(parent, prefix + os.urandom(6).hex())
        try:
            os.mkdir(path)
            return path
        except FileExistsError:
            pass


# --- commands -------------------------------------------------------------------

def cmd_repo(args):
    if len(args) != 1:
        raise Failure("usage", "usage: repo <owner/repo>")
    owner, name = check_repo_name(args[0])
    info = get_json("/repos/%s/%s" % (owner, name))
    rels = get_json("/repos/%s/%s/releases?per_page=30" % (owner, name))
    asset = toolkit_asset()
    out = []
    for r in rels if isinstance(rels, list) else []:
        if r.get("draft"):
            continue
        names = {a.get("name") for a in r.get("assets") or []}
        out.append({"tag": r.get("tag_name"), "name": r.get("name") or r.get("tag_name"),
                    "date": (r.get("published_at") or "")[:10],
                    "prerelease": bool(r.get("prerelease")),
                    "toolkit": asset in names and "SHA256SUMS" in names})
    return {"owner": owner, "repo": name, "default_branch": info.get("default_branch"),
            "releases": out, "toolkit_asset": asset}


def cmd_source(args):
    if len(args) != 3:
        raise Failure("usage", "usage: source <owner/repo> <ref> <dir>")
    owner, name = check_repo_name(args[0])
    ref, parent = args[1], os.path.abspath(os.path.expanduser(args[2]))
    if not ref or ref.startswith("-") or "\0" in ref:
        raise Failure("usage", "%r is not a tag or a branch." % ref)
    commit = get_json("/repos/%s/%s/commits/%s" % (owner, name, urllib.request.quote(ref,
                                                                                  safe="")))
    sha = commit.get("sha") if isinstance(commit, dict) else None
    if not sha or not re.fullmatch(r"[0-9a-f]{40}", sha):
        raise Failure("bad_answer", "GitHub named no commit for %s." % ref)
    emit("log", level="info", text="%s/%s %s is commit %s" % (owner, name, ref, sha))
    target = os.path.join(parent, "%s-%s" % (name, sha[:12]))
    if os.path.exists(target):
        try:
            with open(os.path.join(target, SOURCE_FILE)) as f:
                have = json.load(f)
        except (OSError, ValueError):
            have = {}
        if have.get("commit") == sha:
            return {"dir": target, "commit": sha, "existing": True}
        raise Failure("exists", "%s exists already." % target,
                      "Choose it as a folder, or delete it first.")
    os.makedirs(parent, exist_ok=True)
    work = work_folder(".o2n-fetch-", parent)
    try:
        archive = os.path.join(work, "source.zip")
        size, digest = download("%s/%s/%s/zip/%s" % (codeload_base(), owner, name, sha), archive,
                                "source", "the source")
        install_source(archive, sha, target, work,
                       {"owner": owner, "repo": name, "ref": ref, "commit": sha,
                        "archive_sha256": digest, "archive_size": size},
                       "%s/%s at %s" % (owner, name, ref))
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return {"dir": target, "commit": sha, "existing": False}


def install_source(archive, sha, target, work, record, what):
    """Unpacks the source archive of commit `sha` into `target` (through
    `work`, a folder on the same drive), with SOURCE_FILE from `record`."""
    try:
        zf = zipfile.ZipFile(archive)
    except zipfile.BadZipFile:
        raise Failure("bad_archive", "The source archive is damaged.", "Try again.")
    with zf:
        # GitHub writes the commit into the archive's comment (git archive too).
        named = zf.comment.decode("ascii", "replace").strip()
        if named != sha:
            raise Failure("bad_archive", "The archive names commit %s, not %s." % (
                named or "(none)", sha))
        infos = check_entries(zf)
        roots = {safe_name(i.filename)[0] for i in infos if safe_name(i.filename)}
        if len(roots) != 1:
            raise Failure("bad_archive", "The archive does not hold one folder.")
        bad = zf.testzip()
        if bad:
            raise Failure("bad_archive", "The archive is damaged at %s." % bad, "Try again.")
        tree = os.path.join(work, "tree")
        os.makedirs(tree)
        unpack(zf, infos, tree, strip=1)
    if not os.path.isfile(os.path.join(tree, "tools", "engine", "o2n_engine.py")):
        raise Failure("not_ounce2nx", "%s is not an Ounce2NX checkout (no "
                      "tools/engine/o2n_engine.py)." % what)
    with open(os.path.join(tree, SOURCE_FILE), "w") as f:
        json.dump(dict(record, fetched=time.strftime("%Y-%m-%dT%H:%M:%S")), f, indent=1)
    settle(os.rename, tree, target)


def read_source(checkout):
    try:
        with open(os.path.join(checkout, SOURCE_FILE)) as f:
            src = json.load(f)
    except (OSError, ValueError):
        raise Failure("not_downloaded", "%s was not downloaded by this app (no %s)." % (
            checkout, SOURCE_FILE), "Build the tools from source instead (Setup).")
    for k in ("owner", "repo", "ref", "commit"):
        if not isinstance(src.get(k), str) or not src[k]:
            raise Failure("not_downloaded", "%s in %s has no %s." % (SOURCE_FILE, checkout, k))
    return src


def cmd_toolkit(args):
    if len(args) != 1:
        raise Failure("usage", "usage: toolkit <checkout>")
    checkout = os.path.abspath(os.path.expanduser(args[0]))
    recover_toolkit(checkout)
    src = read_source(checkout)
    owner, name = check_repo_name("%s/%s" % (src["owner"], src["repo"]))
    try:
        rel = get_json("/repos/%s/%s/releases/tags/%s" % (owner, name,
                                                         urllib.request.quote(src["ref"],
                                                                              safe="")))
    except Failure as e:
        if e.code != "not_found":
            raise
        raise Failure("no_toolkit", "%s is no release of %s/%s, so it has no prebuilt tools." % (
            src["ref"], owner, name), "Build the tools from source (Setup).")
    assets = {a.get("name"): a for a in rel.get("assets") or []}
    want = toolkit_asset()
    if want not in assets or "SHA256SUMS" not in assets:
        raise Failure("no_toolkit", "Release %s has no %s." % (src["ref"], want),
                      "Build the tools from source (Setup).")
    work = work_folder(".o2n-toolkit-", checkout)
    try:
        sums_path = os.path.join(work, "SHA256SUMS")
        download(assets["SHA256SUMS"]["browser_download_url"], sums_path, "toolkit", "SHA256SUMS")
        sums = {}
        with open(sums_path, encoding="utf-8", errors="replace") as f:
            for line in f:
                m = re.fullmatch(r"([0-9a-fA-F]{64})\s+\*?(\S+)\s*", line)
                if m:
                    sums[m.group(2)] = m.group(1).lower()
        if want not in sums:
            raise Failure("bad_toolkit", "SHA256SUMS of %s does not list %s." % (src["ref"], want))
        archive = os.path.join(work, want)
        _, digest = download(assets[want]["browser_download_url"], archive, "toolkit",
                             "the prebuilt tools")
        if digest != sums[want]:
            raise Failure("hash_mismatch", "%s does not match its SHA256SUMS line." % want,
                          "Try again.")
        files = install_toolkit(archive, want, digest, checkout, src, work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return {"installed": files, "commit": src["commit"], "ref": src["ref"]}


TOOLKIT_JOURNAL = ".o2n-toolkit-transaction"


@contextlib.contextmanager
def toolkit_lock(checkout):
    lock = open(os.path.join(checkout, ".o2n-toolkit.lock"), "a+b")
    acquired = False
    try:
        if os.name == "nt":
            import msvcrt
            lock.seek(0, os.SEEK_END)
            if not lock.tell():
                lock.write(b"0")
                lock.flush()
            while True:
                try:
                    lock.seek(0)
                    msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
                    acquired = True
                    break
                except OSError:
                    time.sleep(0.05)
        else:
            import fcntl
            fcntl.flock(lock.fileno(), fcntl.LOCK_EX)
            acquired = True
        yield
    finally:
        if acquired:
            if os.name == "nt":
                lock.seek(0)
                msvcrt.locking(lock.fileno(), msvcrt.LK_UNLCK, 1)
            else:
                fcntl.flock(lock.fileno(), fcntl.LOCK_UN)
        lock.close()


def toolkit_destination(checkout, name):
    parts = safe_name(name)
    if (not parts or "/".join(parts) != name or any(":" in part for part in parts) or
            not (name.startswith(TOOLKIT_DIRS) or name == TOOLKIT_FILE.replace(os.sep, "/"))):
        raise Failure("bad_toolkit", "Invalid toolkit destination: %s" % name)
    parent = checkout
    for part in parts[:-1]:
        parent = os.path.join(parent, part)
        if os.path.islink(parent) or getattr(os.path, "isjunction", lambda p: False)(parent):
            raise Failure("bad_toolkit", "Refusing to update a linked directory: %s" % parent)
    return os.path.join(parent, parts[-1])


def _recover_toolkit(checkout):
    journal = os.path.join(checkout, TOOLKIT_JOURNAL)
    if not os.path.isdir(journal):
        return
    with open(os.path.join(journal, "state.json"), encoding="utf-8") as f:
        entries = json.load(f)
    # Validate the entire recovery set before changing even the first file.
    if not isinstance(entries, list) or not entries or os.path.islink(journal):
        raise Failure("bad_toolkit", "Invalid toolkit recovery journal.")
    for index, entry in enumerate(entries):
        if (not isinstance(entry, dict) or not isinstance(entry.get("name"), str) or
                entry.get("kind") not in ("missing", "file", "link")):
            raise Failure("bad_toolkit", "Invalid toolkit recovery entry.")
        toolkit_destination(checkout, entry["name"])
        if entry["kind"] == "file":
            saved = os.path.join(journal, str(index))
            if os.path.islink(saved) or file_sha256(saved) != entry.get("sha256"):
                raise Failure("bad_toolkit", "Toolkit recovery copy damaged: %s" % entry["name"])
    for index, entry in enumerate(entries):
        dst = toolkit_destination(checkout, entry["name"])
        kind = entry["kind"]
        if kind == "missing":
            if os.path.lexists(dst):
                os.unlink(dst)
            continue
        if kind == "link":
            if os.path.islink(dst) and os.readlink(dst) == entry["target"]:
                continue
        elif (os.path.isfile(dst) and not os.path.islink(dst) and
              stat.S_IMODE(os.stat(dst).st_mode) == entry["mode"] and
              file_sha256(dst) == entry["sha256"]):
            continue
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        fd, temp = tempfile.mkstemp(prefix=".o2n-restore-", dir=os.path.dirname(dst))
        os.close(fd)
        try:
            if kind == "link":
                os.unlink(temp)
                os.symlink(entry["target"], temp)
            else:
                shutil.copy2(os.path.join(journal, str(index)), temp)
            os.replace(temp, dst)
        finally:
            if os.path.lexists(temp):
                os.unlink(temp)
    retired = tempfile.mkdtemp(prefix=".o2n-toolkit-retired-", dir=checkout)
    os.rmdir(retired)
    os.replace(journal, retired)
    shutil.rmtree(retired, ignore_errors=True)


def recover_toolkit(checkout):
    """Restore an interrupted toolkit transaction before using the checkout."""
    with toolkit_lock(checkout):
        _recover_toolkit(checkout)


def _publish_toolkit(checkout, tree, files, record, work):
    record_path = os.path.join(work, "toolkit.json")
    with open(record_path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(record, f, indent=1)
    with open(record_path, encoding="utf-8") as f:
        if json.load(f) != record:
            raise OSError("staged toolkit record failed verification")
    names = sorted(files) + [TOOLKIT_FILE.replace(os.sep, "/")]
    sources = [os.path.join(tree, *n.split("/")) for n in sorted(files)] + [record_path]
    with toolkit_lock(checkout):
        _recover_toolkit(checkout)
        backup = os.path.join(work, "backup")
        os.mkdir(backup)
        entries = []
        for index, name in enumerate(names):
            dst = toolkit_destination(checkout, name)
            if os.path.islink(dst):
                entries.append({"name": name, "kind": "link", "target": os.readlink(dst)})
            elif os.path.isfile(dst):
                saved = os.path.join(backup, str(index))
                shutil.copy2(dst, saved)
                digest = file_sha256(saved)
                if digest != file_sha256(dst):
                    raise OSError("toolkit backup failed verification: %s" % dst)
                entries.append({"name": name, "kind": "file", "sha256": digest,
                                "mode": stat.S_IMODE(os.stat(saved).st_mode)})
            elif os.path.lexists(dst):
                raise Failure("exists", "%s is not a regular file." % dst)
            else:
                entries.append({"name": name, "kind": "missing"})
        with open(os.path.join(backup, "state.json"), "w", encoding="utf-8") as f:
            json.dump(entries, f)
        journal = os.path.join(checkout, TOOLKIT_JOURNAL)
        os.replace(backup, journal)
        try:
            for name, source in zip(names, sources):
                dst = toolkit_destination(checkout, name)
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                settle(os.replace, source, dst)
            os.replace(journal, os.path.join(work, "committed"))
        except BaseException:
            _recover_toolkit(checkout)
            raise


def install_toolkit(archive, want, digest, checkout, src, work):
    """Checks the toolkit archive against its manifest and the checkout's
    commit, and puts its files into the checkout; their names."""
    try:
        zf = zipfile.ZipFile(archive)
    except zipfile.BadZipFile:
        raise Failure("bad_toolkit", "%s is damaged." % want)
    with zf:
        infos = check_entries(zf)
        try:
            manifest = json.loads(zf.read("manifest.json").decode("utf-8"))
        except (KeyError, ValueError):
            raise Failure("bad_toolkit", "%s has no readable manifest.json." % want)
        osn, arch = system_tag()
        if manifest.get("commit") != src["commit"]:
            raise Failure("bad_toolkit", "%s was built from commit %s, the checkout is %s." % (
                want, str(manifest.get("commit"))[:12], src["commit"][:12]))
        if manifest.get("os") != osn or manifest.get("arch") != arch:
            raise Failure("bad_toolkit", "%s is for %s-%s." % (want, manifest.get("os"),
                                                               manifest.get("arch")))
        files = manifest.get("files") or {}
        names = {"/".join(safe_name(i.filename)) for i in infos if not i.is_dir()}
        for n in names - {"manifest.json"}:
            if not n.startswith(TOOLKIT_DIRS):
                raise Failure("unsafe_archive", "%s holds %s, outside %s." % (
                    want, n, ", ".join(TOOLKIT_DIRS)))
            if n not in files:
                raise Failure("bad_toolkit", "%s holds %s, which its manifest does not "
                              "list." % (want, n))
        missing = (set(files) | set(TOOLKIT_CRITICAL)) - names
        if missing:
            raise Failure("bad_toolkit", "%s lacks %s." % (want, sorted(missing)[0]))
        tree = os.path.join(work, "tree")
        os.makedirs(tree)
        unpack(zf, [i for i in infos if i.filename != "manifest.json"], tree)
    for n, h in files.items():
        if file_sha256(os.path.join(tree, *n.split("/"))) != h:
            raise Failure("hash_mismatch", "%s in %s does not match its manifest." % (n, want))
    record = dict(manifest, asset=want, asset_sha256=digest, ref=src["ref"],
                  installed=time.strftime("%Y-%m-%dT%H:%M:%S"))
    _publish_toolkit(checkout, tree, files, record, work)
    return sorted(files)


def drop_stale(folder):
    """Deletes the temporary folders that killed runs left in folder. One of
    the last hour may be another run's, at work."""
    for n in os.listdir(folder) if os.path.isdir(folder) else []:
        d = os.path.join(folder, n)
        try:
            if re.match(r"\.o2n-(python|app|toolkit)-", n) and \
                    time.time() - os.stat(d).st_mtime > 3600:
                shutil.rmtree(d)
        except OSError:
            pass  # another run deletes it, too


def cmd_bundled(args):
    """Installs the version the app carries: its Python, the checkout of its
    commit and that commit's prebuilt tools. Nothing runs from the app's own
    folder afterwards (an AppImage's goes away when it closes, and a shader
    pack build outlives the app)."""
    if len(args) != 2:
        raise Failure("usage", "usage: bundled <payload> <dir>")
    payload, parent = (os.path.abspath(os.path.expanduser(a)) for a in args)
    try:
        with open(os.path.join(payload, PAYLOAD_FILE), encoding="utf-8") as f:
            p = json.load(f)
    except (OSError, ValueError):
        raise Failure("no_payload", "This app comes with no version of its own.")
    sha = p.get("commit") if isinstance(p, dict) else None
    if not isinstance(sha, str) or not re.fullmatch(r"[0-9a-f]{40}", sha):
        raise Failure("bad_payload", "%s names no commit." % PAYLOAD_FILE)
    owner, name = check_repo_name("%s/%s" % (p.get("owner"), p.get("repo")))
    ref = p.get("ref") if isinstance(p.get("ref"), str) and p.get("ref") else sha

    def item(key):
        n = p.get(key)
        if not isinstance(n, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._+\-]*", n):
            raise Failure("bad_payload", "%s names no %s." % (PAYLOAD_FILE, key))
        path = os.path.join(payload, n)
        if not os.path.isfile(path) or file_sha256(path) != p.get(key + "_sha256"):
            raise Failure("hash_mismatch", "The app's copy of %s is damaged." % n,
                          "Download the app again.")
        return path
    source, toolkit = item("source"), item("toolkit")
    target = os.path.join(parent, "checkouts", "%s-%s" % (name, sha[:12]))
    for folder in (os.path.join(parent, "python"), os.path.dirname(target), target):
        drop_stale(folder)
    py = install_python(payload, parent, p.get("python"))

    existing = os.path.exists(target)
    if existing:
        try:
            with open(os.path.join(target, SOURCE_FILE), encoding="utf-8") as f:
                have = json.load(f)
        except (OSError, ValueError):
            have = {}
        if have.get("commit") != sha:
            raise Failure("exists", "%s exists already." % target, "Delete it first.")
    else:
        os.makedirs(os.path.dirname(target), exist_ok=True)
        work = work_folder(".o2n-app-", os.path.dirname(target))
        try:
            emit("progress", task="source", done=0, total=0, unit="", text="Unpacking the source")
            install_source(source, sha, target, work,
                           {"owner": owner, "repo": name, "ref": ref, "commit": sha,
                            "origin": "app", "archive_sha256": p["source_sha256"],
                            "archive_size": os.path.getsize(source)}, "The app's source")
        finally:
            shutil.rmtree(work, ignore_errors=True)
    if not toolkit_installed(target, sha, p["toolkit_sha256"]):
        work = work_folder(".o2n-toolkit-", target)
        try:
            emit("progress", task="toolkit", done=0, total=0, unit="",
                 text="Unpacking the tools")
            install_toolkit(toolkit, os.path.basename(toolkit), p["toolkit_sha256"], target,
                            {"commit": sha, "ref": ref}, work)
        finally:
            shutil.rmtree(work, ignore_errors=True)
    return {"dir": target, "commit": sha, "python": py, "existing": existing}


def toolkit_installed(target, sha, digest):
    with toolkit_lock(target):
        _recover_toolkit(target)
        try:
            with open(os.path.join(target, TOOLKIT_FILE), encoding="utf-8") as f:
                tk = json.load(f)
            if not isinstance(tk, dict) or tk.get("commit") != sha or tk.get("asset_sha256") != digest:
                return False
            files = tk.get("files")
            if not isinstance(files, dict) or not set(TOOLKIT_CRITICAL).issubset(files):
                return False
            return all(file_sha256(os.path.join(target, *safe_name(name))) == digest
                       for name, digest in files.items())
        except (OSError, ValueError, Failure):
            return False


def install_python(payload, parent, name):
    """Copies the payload's Python to <parent>/python/<name> once; its
    executable."""
    if not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._+\-]*", name):
        raise Failure("bad_payload", "%s names no Python." % PAYLOAD_FILE)
    exe = ["python.exe"] if os.name == "nt" else ["bin", "python3"]
    src = os.path.join(payload, "python")
    if not os.path.isfile(os.path.join(src, *exe)):
        raise Failure("bad_payload", "The app's Python is missing.", "Download the app again.")
    dest = os.path.join(parent, "python", name)
    if not (os.path.isfile(os.path.join(dest, ".o2n-complete")) and
            os.path.isfile(os.path.join(dest, *exe))):
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        work = work_folder(".o2n-python-", os.path.dirname(dest))
        try:
            total = sum(len(files) for _, _, files in os.walk(src))
            done = [0]

            def copy(a, b):
                shutil.copy2(a, b)
                done[0] += 1
                if done[0] % 250 == 0:
                    emit("progress", task="python", done=done[0], total=total, unit="files",
                         text="Copying Python")
            emit("progress", task="python", done=0, total=total, unit="files",
                 text="Copying Python")
            tree = os.path.join(work, "python")
            shutil.copytree(src, tree, symlinks=True, copy_function=copy)
            with open(os.path.join(tree, ".o2n-complete"), "w") as f:
                f.write(name + "\n")
            if os.path.exists(dest):  # a copy that did not finish
                shutil.rmtree(dest)
            settle(os.rename, tree, dest)
            emit("progress", task="python", done=total, total=total, unit="files",
                 text="Python copied")
        finally:
            shutil.rmtree(work, ignore_errors=True)
    return os.path.join(dest, *exe)


def file_sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(CHUNK), b""):
            h.update(chunk)
    return h.hexdigest()


COMMANDS = {"hello": lambda a: {}, "repo": cmd_repo, "source": cmd_source,
            "toolkit": cmd_toolkit, "bundled": cmd_bundled}


def main(argv):
    emit("hello", protocol=PROTOCOL, engine="o2n-fetch", version=VERSION,
         platform="-".join(system_tag()))
    ok = False
    # The app's Stop (it is closed, too) as a KeyboardInterrupt: what is half
    # unpacked goes. Windows ends the process at once.
    signal.signal(signal.SIGTERM, signal.default_int_handler)
    try:
        if not argv or argv[0] not in COMMANDS:
            raise Failure("usage", "commands: " + ", ".join(COMMANDS))
        emit("result", data=COMMANDS[argv[0]](argv[1:]))
        ok = True
    except Failure as e:
        emit("error", code=e.code, text=e.text, fix=e.fix)
    except KeyboardInterrupt:
        emit("error", code="stopped", text="Stopped.", fix="")
    except Exception as e:  # never a bare traceback on the protocol's stdout
        emit("error", code="internal", text="%s: %s" % (type(e).__name__, e), fix="")
    emit("end", ok=ok)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
