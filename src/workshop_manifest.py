"""Check a DST UGC library while the server holds exclusive Workshop access."""
import hashlib
import os
import re
import shutil
import stat
import struct
import sys
import tempfile
import zlib
from pathlib import Path


def keyvalues(text):
    # Keep spans so removing one Installed record preserves Steam's other fields.
    tokens = re.finditer(r'\s+|//[^\n]*|"(?:\\.|[^"\\])*"|[{}]|.', text)
    tokens = iter(t for t in tokens if not t[0].isspace() and not t[0].startswith('//'))

    def section(nested):
        values = {}
        for key in tokens:
            if key[0] == '}' and nested:
                return values, key.end()
            value = next(tokens, None)
            if not key[0].startswith('"') or value is None:
                raise ValueError('invalid ACF key')
            name = key[0][1:-1]
            if name in values:
                raise ValueError('duplicate ACF key ' + name)
            if value[0] == '{':
                data, end = section(True)
            elif value[0].startswith('"'):
                data, end = value[0][1:-1], value.end()
            else:
                raise ValueError('invalid ACF value')
            values[name] = (data, key.start(), end)
        if nested:
            raise ValueError('truncated ACF section')
        return values, len(text)

    return section(False)[0]


def varint(data, pos):
    value = 0
    for shift in range(0, 70, 7):
        if pos >= len(data):
            break
        byte = data[pos]
        pos += 1
        value |= (byte & 127) << shift
        if byte < 128:
            return value, pos
    raise ValueError('invalid manifest varint')


def fields(data):
    pos = 0
    while pos < len(data):
        key, pos = varint(data, pos)
        wire = key & 7
        if wire == 0:
            value, pos = varint(data, pos)
        else:
            if wire == 2:
                size, pos = varint(data, pos)
            elif wire in (1, 5):
                size = 8 if wire == 1 else 4
            else:
                raise ValueError('unknown manifest wire type')
            value = data[pos:pos + size]
            if len(value) != size:
                raise ValueError('truncated manifest field')
            pos += size
        yield key >> 3, value


def mappings(path, gid):
    data = path.read_bytes()
    pos = 0
    sections = []
    for magic in (0x71f617d0, 0x1f4812be, 0x1b81b817):
        tag, size = struct.unpack_from('<II', data, pos)
        pos += 8
        if tag != magic or pos + size > len(data):
            raise ValueError('invalid manifest section')
        sections.append(data[pos:pos + size])
        pos += size
    payload, header, _ = sections
    meta = dict(fields(header))
    if (data[pos:] != struct.pack('<I', 0x32c415ab) or meta.get(1) != 322330
            or meta.get(2) != int(gid) or meta.get(4, 0)
            or meta.get(9) != zlib.crc32(data[4:8 + len(payload)])):
        raise ValueError('manifest identity, encryption or checksum mismatch')
    entries = []
    for tag, message in fields(payload):
        if tag != 1:
            continue
        item = dict(fields(message))
        name = item[1].decode().replace(chr(92), '/')
        flags, size, digest = item.get(3, 0), item.get(2, 0), item.get(5, b'')
        if not isinstance(flags, int) or any(part in ('', '.', '..') for part in name.split('/')) or chr(0) in name or flags & 512 or item.get(7):
            raise ValueError('unsupported manifest path or link')
        directory = bool(flags & 64)
        if not directory and (not isinstance(size, int) or len(digest) != 20):
            raise ValueError('missing file checksum')
        entries.append((name, directory, size, digest))
    if not entries or sum(size for _, directory, size, _ in entries if not directory) != meta.get(5, 0):
        raise ValueError('incomplete file list')
    return entries


def mismatch(folder, entries):
    # Walk actual parents once. Never follow links into another item or a FIFO.
    directories = {folder}
    for name, directory, _, _ in entries:
        p = folder / name
        parent = p if directory else p.parent
        while parent != folder and parent not in directories:
            directories.add(parent)
            parent = parent.parent
    try:
        for p in directories:
            if not stat.S_ISDIR(p.lstat().st_mode):
                return f'{p} is not a directory'
        for name, directory, size, digest in entries:
            if directory:
                continue
            p = folder / name
            info = p.lstat()
            if not stat.S_ISREG(info.st_mode) or info.st_size != size:
                return f'{p} type or size mismatch'
            if size or digest != bytes(20):
                h = hashlib.sha1()
                with p.open('rb') as f:
                    for block in iter(lambda: f.read(1024 * 1024), b''):
                        h.update(block)
                if h.digest() != digest:
                    return f'{p} SHA-1 mismatch'
    except (FileNotFoundError, NotADirectoryError) as exc:
        return f'{exc.filename} missing'
    return None


def atomic_write(path, text, mode):
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as f:
        tmp = Path(f.name)
        try:
            os.fchmod(f.fileno(), mode)
            f.write(text.encode())
            f.flush()
            os.fsync(f.fileno())
            os.replace(tmp, path)
        finally:
            tmp.unlink(missing_ok=True)


def identifier(s):
    return bool(re.fullmatch(r'[1-9][0-9]{0,19}', s)) and int(s) < 2**64


def scan(root, depots, confirm):
    acf = root / 'appworkshop_322330.acf'
    journal = root / '.fl-workshop-repair-322330'
    content = root / 'content' / '322330'
    if any(p.is_symlink() for p in (root / 'content', content, acf, journal)):
        raise ValueError('unexpected link in Workshop library layout')
    pending = set(journal.read_text().splitlines()) if journal.exists() else set()
    if not all(identifier(i) for i in pending):
        raise ValueError('invalid Workshop repair journal')
    if not confirm and not acf.exists() and not pending:
        print('[fl_server_patch] no installed Workshop manifest index', file=sys.stderr)
        return
    text = ''
    installed = {}
    if acf.exists():
        text = acf.read_bytes().decode()
        app = keyvalues(text)['AppWorkshop'][0]
        if app['appid'][0] != '322330':
            raise ValueError('unexpected Workshop app ID')
        installed = app.get('WorkshopItemsInstalled', ({},))[0]
    if confirm and (not pending or not pending.issubset(installed)):
        raise ValueError('Steam did not record all repaired items as installed')
    remove = []
    for item, (record, start, end) in installed.items():
        if not identifier(item):
            raise ValueError('invalid installed Workshop ID')
        if confirm and item not in pending:
            continue
        if item not in pending or confirm or (content / item).is_dir():
            gid = record.get('manifest', ('',))[0]
            try:
                if not identifier(gid):
                    raise ValueError('no installed depot manifest ID')
                filename = f'322330_{gid}.manifest'
                path = next((d / filename for d in depots if (d / filename).is_file()), None)
                if path is None:
                    raise ValueError('manifest not cached')
                entries = mappings(path, gid)
            except (KeyError, TypeError, ValueError, struct.error) as exc:
                if confirm:
                    raise ValueError(f'Mod {item}: cannot confirm repaired content: {exc}') from exc
                if item in pending:
                    raise ValueError(f'Mod {item}: cannot resume repair: {exc}') from exc
                print(f'[fl_server_patch] Mod {item}: cannot verify manifest {gid}: {exc}; skipped', file=sys.stderr)
                continue
            reason = mismatch(content / item, entries)
            if reason is None:
                if not confirm:
                    pending.discard(item)
                continue
            if confirm:
                raise ValueError(f'Mod {item} still invalid after download: {reason}')
            print(f'[fl_server_patch] Mod {item}: {reason}; clearing and downloading again', file=sys.stderr, flush=True)
            pending.add(item)
        remove.append((start, end))
    if confirm:
        return
    if not pending:
        journal.unlink(missing_ok=True)
        return
    # Persist IDs before touching the installed state. An interrupted repair is replayed.
    atomic_write(journal, ''.join(i + chr(10) for i in sorted(pending)), 0o600)
    for item in sorted(pending):
        folder = content / item
        try:
            mode = folder.lstat().st_mode
        except FileNotFoundError:
            continue
        if stat.S_ISDIR(mode):
            shutil.rmtree(folder)
        else:
            folder.unlink()
    if remove:
        for start, end in reversed(remove):
            text = text[:start] + text[end:]
        atomic_write(acf, text, stat.S_IMODE(acf.stat().st_mode))


if __name__ == '__main__':
    mode, root, home, steam = sys.argv[1:]
    root = Path(root)
    depots = [root / 'depotcache', root.parent / 'depotcache']
    if steam:
        depots.append(Path(steam) / 'depotcache')
    if home:
        depots.extend(Path(home) / base / 'depotcache' for base in ('Steam', '.steam/steam', '.local/share/Steam'))
    scan(root, depots, mode == 'confirm')
