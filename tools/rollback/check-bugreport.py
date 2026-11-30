#!/usr/bin/env python3
"""Checks a Mawarunco bug report zip before anyone opens it.

Players create the zip with "Report a bug" in the start window and send it to the developer (Discord,
e-mail, ...). Anyone can send a zip with that name, so a received file is treated as untrusted:

  python -I check-bugreport.py Mawarunco-bugreport-20261130-120000.zip
  python -I check-bugreport.py report.zip --extract C:\\BugReports

The zip is read in memory, never unpacked by this script unless every check passes, and then only the
allowed files are written. Checks:
  - only the file names the start window writes (system.txt, report.txt, PCSX2.ini, manifest.txt,
    logs/emulog*.txt, logs/perf-*.txt, crash/crash-*.txt|dmp); no folders, links, absolute or ".." paths,
    duplicates, encryption or unusual compression
  - size limits per file and in total, enforced while reading (zip bombs stop at the limit)
  - text files contain text (no NUL or other control bytes); a crash dump starts with the minidump
    signature "MDMP"
  - manifest.txt lists every other file with its size and SHA-256, and they match
  - time stamps and versions agree, mostly to the second: manifest.txt, system.txt, the zip entry times,
    the time in each log's name and the "Bug report:" marker the program writes into emulog.txt
  - warns about anything that still looks like a public IP address or a Windows user folder

The manifest shows the zip is complete and unchanged since it was packed, as far as a plain checksum can:
the program is open source, so a determined forger can write a matching manifest. What makes a forged zip
harmless is the strict list of allowed files and that you only read them as text. Open .txt/.ini files in
a text editor; open a .dmp only with a debugger (WinDbg/cdb) and only if you need it. Never run anything
from a report.

Standard library only. Exit code 0: report OK; 1: rejected; 2: usage error.
"""

import argparse
import datetime
import hashlib
import io
import os
import re
import stat
import sys
import zipfile

MAX_ARCHIVE = 64 << 20          # bytes of the zip file itself
MAX_ENTRIES = 20
MAX_TEXT = 16 << 20             # one text file, uncompressed (logs are cut to 6 MB by the program)
MAX_DUMP = 64 << 20             # one crash dump
MAX_TOTAL = 160 << 20           # everything together

TEXT_NAMES = [
    re.compile(r'system\.txt'),
    re.compile(r'report\.txt'),
    re.compile(r'PCSX2\.ini'),
    re.compile(r'logs/emulog\.txt'),
    re.compile(r'logs/emulog-\d{8}-\d{6}\.txt'),
    re.compile(r'logs/perf-\d{8}-\d{6}\.txt'),
    re.compile(r'crash/crash-\d{4}(-\d{2}){5}-\d{3}\.txt'),
]
DUMP_NAME = re.compile(r'crash/crash-\d{4}(-\d{2}){5}-\d{3}\.dmp')
MANIFEST = 'manifest.txt'
MANIFEST_LINE = re.compile(r'([0-9a-f]{64})  (\d{1,12})  (\S+)')

# Bytes that never appear in the program's text files (tab, line feed, carriage return and ESC are fine).
CONTROL = re.compile(rb'[\x00-\x08\x0b\x0c\x0e-\x1a\x1c-\x1f\x7f]')
IPV4 = re.compile(r'(?<![\w.])(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})(?![\w]|\.\d)')
USER_FOLDER = re.compile(r'[A-Za-z]:[\\/]Users[\\/](?!%)[^\\/\s"\']+', re.IGNORECASE)


class Rejected(Exception):
    pass


def kind_of(name):
    if name == MANIFEST:
        return 'manifest'
    if any(p.fullmatch(name) for p in TEXT_NAMES):
        return 'text'
    if DUMP_NAME.fullmatch(name):
        return 'dump'
    return None


def read_limited(archive, info, limit):
    """Reads one entry, stopping at the limit whatever the header claims (zip bombs)."""
    out = io.BytesIO()
    with archive.open(info) as f:
        while True:
            chunk = f.read(1 << 16)
            if not chunk:
                break
            out.write(chunk)
            if out.tell() > limit:
                raise Rejected(f'{info.filename}: larger than {limit >> 20} MB')
    return out.getvalue()


def is_public_ipv4(m):
    parts = [int(x) for x in m.groups()]
    if any(p > 255 for p in parts):
        return False
    a, b = parts[0], parts[1]
    if a in (0, 10, 127) or a >= 224:
        return False
    if (a == 172 and 16 <= b <= 31) or (a == 192 and b == 168) or (a == 169 and b == 254) or (a == 100 and 64 <= b <= 127):
        return False
    return True


SECOND = datetime.timedelta(seconds=1)
# Zip entry times are stored to 2 seconds, rounded down.
TOLERANCE = 2 * SECOND
EMULOG_TIME = re.compile(r'\[\s*(\d+)[.,](\d+)\]')
NAME_STAMP = re.compile(r'(\d{8}-\d{6})')


def stamp_of(text, fmt):
    try:
        return datetime.datetime.strptime(text, fmt)
    except ValueError:
        raise Rejected(f'impossible time {text!r}')


def check_times(path, infos, files, version, created, zone):
    """Time stamps and versions the program writes must agree with each other, mostly to the second:
    the program takes one moment for the zip name, system.txt, manifest.txt, the zip entry times of the
    files it writes itself and a marker line in emulog.txt; logs keep their own modification time.
    Returns warnings; raises Rejected."""
    warnings = []
    when = {info.filename: datetime.datetime(*info.date_time) for info in infos}

    def fail(text):
        raise Rejected(f'{text} (created {created} according to manifest.txt)')

    for name in ('system.txt', 'report.txt', MANIFEST):
        if name in when and abs(when[name] - created) > TOLERANCE:
            fail(f'{name} has the zip time {when[name]}, but the program writes it at the report time')
    for name, t in when.items():
        if t > created + TOLERANCE:
            fail(f'{name} was changed at {t}, after the report was created')

    system = files.get('system.txt', b'').decode('utf-8', 'replace').splitlines()
    if not system or not system[0].startswith(f'Mawarunco {version} ('):
        fail(f'system.txt names a different version than manifest.txt ({version})')
    if f'Report created {created:%Y-%m-%d %H:%M:%S}' not in system:
        fail('system.txt has a different creation time')

    for name, data in files.items():
        base = name.rsplit('/', 1)[-1]
        if name.startswith('logs/emulog-'):
            # A previous run's log, renamed to its own modification time.
            stamp = stamp_of(NAME_STAMP.search(base).group(1), '%Y%m%d-%H%M%S')
            if abs(when[name] - stamp) > TOLERANCE:
                fail(f'{name} was changed at {when[name]}, not at the time in its name')
        elif name.startswith('logs/perf-'):
            # Named when the session started, written until it ended.
            stamp = stamp_of(NAME_STAMP.search(base).group(1), '%Y%m%d-%H%M%S')
            if when[name] + TOLERANCE < stamp:
                fail(f'{name} was changed at {when[name]}, before the time in its name')
            if f'Started: {stamp:%Y-%m-%d %H:%M}' not in data.decode('utf-8', 'replace').splitlines()[:5]:
                fail(f'{name}: its "Started:" line does not match the time in its name')
        elif name.startswith('crash/'):
            # Written at the moment of the crash; the program packs dumps up to 14 days old.
            stamp = stamp_of(base[len('crash-'):len('crash-') + 19], '%Y-%m-%d-%H-%M-%S')
            if not (stamp - TOLERANCE <= when[name] <= stamp + datetime.timedelta(minutes=5)):
                fail(f'{name} was changed at {when[name]}, not at the time in its name')
            if created - when[name] > datetime.timedelta(days=15):
                fail(f'{name} is older than the 14 days the program packs')

    if 'logs/emulog.txt' in files:
        # The running program's log: it starts with the version and ends with "Bug report: <zip name>",
        # written the moment the report was made. Its times (seconds since the program started) only grow.
        log = files['logs/emulog.txt'].decode('utf-8', 'replace').splitlines()
        if not any(line.endswith(f'] PCSX2 {version}') for line in log[:20]):
            fail(f'logs/emulog.txt is not from version {version}')
        marker = f'] Bug report: Mawarunco-bugreport-{created:%Y%m%d-%H%M%S}.zip'
        marker_time = None
        previous = 0.0
        for number, line in enumerate(log, 1):
            m = EMULOG_TIME.match(line)
            if not m:
                continue
            seconds = float(f'{m.group(1)}.{m.group(2)}')
            if seconds < previous - 1.0:
                fail(f'logs/emulog.txt:{number}: time goes backwards ({previous:.3f} -> {seconds:.3f})')
            previous = max(previous, seconds)
            if line.endswith(marker):
                marker_time = seconds
        if marker_time is None:
            fail('logs/emulog.txt has no "Bug report:" line for this report')
        started = created - datetime.timedelta(seconds=marker_time)
        if when['logs/emulog.txt'] + 5 * SECOND < started:
            fail(f'logs/emulog.txt is dated {when["logs/emulog.txt"]}, before the program started ({started:%Y-%m-%d %H:%M:%S})')
        for name in files:
            # Earlier runs are renamed when the program starts. Two copies started from the same folder
            # can break this, so only a warning.
            if name.startswith('logs/emulog-') and when[name] > started + 5 * SECOND:
                warnings.append(f'{name} is dated {when[name]}, after this run started ({started:%Y-%m-%d %H:%M:%S})')
    else:
        warnings.append('no logs/emulog.txt (file logging switched off?): fewer cross-checks were possible')

    m = re.fullmatch(r'Mawarunco-bugreport-(\d{8}-\d{6})(?: ?\(\d+\))?\.zip', os.path.basename(path))
    if m and m.group(1) != f'{created:%Y%m%d-%H%M%S}':
        warnings.append(f'the zip name says {m.group(1)}, manifest.txt says {created} (renamed?)')
    now = datetime.datetime.now()
    if created > now + datetime.timedelta(days=1):
        warnings.append(f'created {created} {zone}, in the future (the player\'s clock is wrong?)')
    elif now - created > datetime.timedelta(days=90):
        warnings.append(f'created {created} {zone}, more than 90 days ago')
    return warnings


def check(path):
    """Returns (files: {name: bytes}, version, warnings). Raises Rejected."""
    size = os.path.getsize(path)
    if size > MAX_ARCHIVE:
        raise Rejected(f'the zip is {size >> 20} MB (limit {MAX_ARCHIVE >> 20} MB)')
    with open(path, 'rb') as f:
        if f.read(4) != b'PK\x03\x04':
            raise Rejected('not a zip file')
    try:
        archive = zipfile.ZipFile(path)
    except zipfile.BadZipFile as e:
        raise Rejected(f'damaged zip: {e}')

    with archive:
        infos = archive.infolist()
        if not infos or len(infos) > MAX_ENTRIES:
            raise Rejected(f'{len(infos)} entries (expected 1 to {MAX_ENTRIES})')
        seen = set()
        files = {}
        total = 0
        for info in infos:
            name = info.filename
            if name in seen or name.lower() in {n.lower() for n in seen}:
                raise Rejected(f'{name!r}: listed twice')
            seen.add(name)
            kind = kind_of(name)
            if kind is None:
                raise Rejected(f'{name!r}: not a file the start window writes')
            if info.is_dir() or stat.S_ISLNK(info.external_attr >> 16):
                raise Rejected(f'{name}: folder or link')
            if info.flag_bits & 0x1:
                raise Rejected(f'{name}: encrypted')
            if info.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
                raise Rejected(f'{name}: unusual compression ({info.compress_type})')
            limit = MAX_DUMP if kind == 'dump' else MAX_TEXT
            if info.file_size > limit:
                raise Rejected(f'{name}: {info.file_size >> 20} MB (limit {limit >> 20} MB)')
            data = read_limited(archive, info, limit)
            total += len(data)
            if total > MAX_TOTAL:
                raise Rejected(f'more than {MAX_TOTAL >> 20} MB in total')
            if kind == 'dump':
                if not data.startswith(b'MDMP'):
                    raise Rejected(f'{name}: not a Windows minidump')
            else:
                bad = CONTROL.search(data)
                if bad:
                    raise Rejected(f'{name}: binary content at byte {bad.start()} (expected text)')
            files[name] = data

    if MANIFEST not in files:
        raise Rejected('manifest.txt is missing (zip not made by Mawarunco v0.5.2 or later?)')
    if infos[-1].filename != MANIFEST:
        raise Rejected('manifest.txt is not the last file')
    lines = files[MANIFEST].decode('utf-8', 'strict').splitlines()
    if len(lines) < 2 or not lines[0].startswith('Mawarunco bug report, format 1') or not lines[1].startswith('version '):
        raise Rejected('manifest.txt: unknown format')
    version = lines[1][len('version '):].strip()
    m = re.fullmatch(r'created (\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) ([+-]\d{4})', lines[2]) if len(lines) > 2 else None
    if not m:
        raise Rejected('manifest.txt: no valid "created" line')
    try:
        created = datetime.datetime.strptime(m.group(1), '%Y-%m-%d %H:%M:%S')
    except ValueError:
        raise Rejected(f'manifest.txt: impossible time {m.group(1)!r}')
    zone = m.group(2)
    listed = {}
    for line in lines[3:]:
        m = MANIFEST_LINE.fullmatch(line)
        if not m:
            raise Rejected(f'manifest.txt: unexpected line {line[:80]!r}')
        digest, length, name = m.group(1), int(m.group(2)), m.group(3)
        if name in listed or name == MANIFEST:
            raise Rejected(f'manifest.txt: {name} listed twice')
        listed[name] = (digest, length)
    others = set(files) - {MANIFEST}
    if set(listed) != others:
        missing = sorted(set(listed) - others)
        extra = sorted(others - set(listed))
        raise Rejected(f'manifest.txt does not match the files (missing: {missing}, not listed: {extra})')
    for name, (digest, length) in listed.items():
        data = files[name]
        if len(data) != length or hashlib.sha256(data).hexdigest() != digest:
            raise Rejected(f'{name}: changed after packing (size or SHA-256 differs from manifest.txt)')

    warnings = check_times(path, infos, files, version, created, zone)
    for name, data in files.items():
        if kind_of(name) != 'text':
            continue
        text = data.decode('utf-8', 'replace')
        for number, line in enumerate(text.splitlines(), 1):
            if any(is_public_ipv4(m) for m in IPV4.finditer(line)):
                warnings.append(f'{name}:{number}: looks like an IP address')
            if USER_FOLDER.search(line):
                warnings.append(f'{name}:{number}: looks like a Windows user folder')
    return files, version, warnings


def extract(path, files, target_root):
    base = os.path.splitext(os.path.basename(path))[0]
    base = re.sub(r'[^A-Za-z0-9_.-]', '_', base) or 'report'
    target = os.path.join(target_root, base)
    if os.path.exists(target):
        raise SystemExit(f'{target} exists already, nothing written')
    for name, data in files.items():
        # Names passed the allow-list above: plain relative paths with known folders only.
        out = os.path.join(target, *name.split('/'))
        os.makedirs(os.path.dirname(out), exist_ok=True)
        with open(out, 'xb') as f:
            f.write(data)
    return target


def main():
    parser = argparse.ArgumentParser(description='Check a Mawarunco bug report zip.')
    parser.add_argument('zip')
    parser.add_argument('--extract', metavar='FOLDER', help='write the files to FOLDER/<zip name>/ if the zip is OK')
    args = parser.parse_args()
    if not os.path.isfile(args.zip):
        print(f'not found: {args.zip}', file=sys.stderr)
        return 2
    try:
        files, version, warnings = check(args.zip)
    except Rejected as e:
        print(f'REJECTED: {e}')
        print('Do not open this zip by hand. Ask the player to create a new report with "Report a bug".')
        return 1
    except (UnicodeDecodeError, zipfile.BadZipFile, OSError, EOFError) as e:
        print(f'REJECTED: unreadable ({type(e).__name__})')
        return 1

    print(f'OK: Mawarunco bug report, version {version}')
    for name, data in files.items():
        print(f'  {name:42} {len(data) // 1024:>7} KB')
    if 'report.txt' in files:
        print('\n--- report.txt ---')
        print(files['report.txt'].decode('utf-8', 'replace').strip())
        print('------------------')
    if 'system.txt' in files:
        print(files['system.txt'].decode('utf-8', 'replace').strip())
    if any(kind_of(n) == 'dump' for n in files):
        print('\nContains a crash dump: open it only with WinDbg/cdb, never with other programs.')
    if warnings:
        print('\nPrivacy warnings (do not share these files further):')
        for w in warnings[:20]:
            print('  ' + w)
        if len(warnings) > 20:
            print(f'  ... and {len(warnings) - 20} more')
    if args.extract:
        print(f'\nWritten to {extract(args.zip, files, args.extract)}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
