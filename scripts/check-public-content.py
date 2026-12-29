"""Check working files or exact index blobs. Paths arrive NUL-delimited."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

LIMIT = 4 << 20


def blobs(paths, cached):
    if not cached:
        for name in paths:
            path = Path(name)
            if path.is_symlink():
                yield name, os.fsencode(os.readlink(path))
            else:
                with path.open('rb') as file:
                    yield name, file.read(LIMIT + 1)
        return
    # Feed only object IDs to the line-oriented batch protocol. Names may
    # contain newlines, colons or characters that look like revision syntax.
    git = ['git', '-c', f'safe.directory={Path.cwd().as_posix()}']
    index = subprocess.check_output([*git, 'ls-files', '--stage', '-z'])
    objects = {}
    for record in index.split(b'\0')[:-1]:
        meta, name = record.split(b'\t', 1)
        mode, oid, stage = meta.split()
        if stage != b'0' or mode == b'160000':
            raise ValueError('unmerged entry or submodule: %r' % name)
        objects[os.fsdecode(name)] = oid
    with tempfile.TemporaryFile() as requests:
        for name in paths:
            requests.write(objects[name] + b'\n')
        requests.seek(0)
        with subprocess.Popen([*git, 'cat-file', '--batch'], stdin=requests,
                              stdout=subprocess.PIPE) as proc:
            for name in paths:
                oid, kind, size = proc.stdout.readline().split()
                if oid != objects[name] or kind != b'blob' or int(size) > LIMIT:
                    raise ValueError('invalid or oversized blob: %r' % name)
                data = proc.stdout.read(int(size))
                if len(data) != int(size) or proc.stdout.read(1) != b'\n':
                    raise ValueError('incomplete blob: %r' % name)
                yield name, data
            if proc.wait():
                raise SystemExit('public-tree: git cat-file failed')


def main():
    names = sys.stdin.buffer.read().split(b'\0')
    if names.pop():
        raise ValueError('incomplete file list')
    paths = [os.fsdecode(n).removeprefix('./') for n in names]
    paths.sort(key=lambda n: not bool(re.fullmatch('games/[^/]+/profile.ini', n)))
    patterns = [b'/ho' + b'me/', b'/run/me' + b'dia/', b'/Us' + b'ers/']
    titles = []
    try:
        lines = (Path(sys.argv[1]) / 'private' / 'denylist.txt').read_bytes().splitlines()
    except FileNotFoundError:
        lines = []
    for line in lines:
        if line.startswith(b'title:'):
            titles.append(line[6:])
        elif line and not line.startswith(b'#'):
            patterns.append(line)
    # Keep grep's extended regular expression syntax for private rules.
    with tempfile.TemporaryDirectory() as tmp:
        def scan(group, label, rules):
            if not rules:
                return
            rules_path = Path(tmp) / 'rules'
            rules_path.write_bytes(b'\n'.join(rules) + b'\n')
            result = subprocess.run(['grep', '-El', '-f', 'rules', '--', *group],
                                    cwd=tmp, stdout=subprocess.PIPE)
            if result.returncode not in (0, 1):
                raise SystemExit('public-tree: grep failed')
            for key in result.stdout.splitlines():
                print('public-tree: %s in %r' % (label, group[key.decode()]), file=sys.stderr)
            return result.returncode == 0

        failed = False
        group, named = {}, {}
        for i, (name, data) in enumerate(blobs(paths, sys.argv[2] == '--cached')):
            if len(data) > LIMIT or data.startswith(b'LNXNPACK'):
                raise SystemExit('public-tree: oversized file or network pack: %r' % name)
            key = str(i % 128)
            if b'\0' not in data[:8192]:
                (Path(tmp) / key).write_bytes(data)
                group[key] = name
                if re.fullmatch('games/[^/]+/profile.ini', name):
                    for title in re.findall(rb'(?m)^\s*title_id\s*=\s*(?:0[xX])?([a-fA-F0-9]{16})', data):
                        titles.append(re.sub(rb'[a-f]', lambda m: b'[' + m[0] + m[0].upper() + b']', title.lower()))
                if not name.startswith(('games/', 'third_party/')):
                    named[key] = name
            if key == '127' or i + 1 == len(paths):
                if group:
                    failed |= bool(scan(group, 'private pattern', patterns))
                if named:
                    failed |= bool(scan(named, 'title outside games', titles))
                group.clear()
                named.clear()
        if failed:
            raise SystemExit(1)


if __name__ == '__main__':
    main()
