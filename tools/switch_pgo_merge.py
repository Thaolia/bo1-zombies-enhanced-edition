#!/usr/bin/env python3
"""Merge the Switch PGO training NRO's streams into .gcda files (docs/PORTING.md, "Switch PGO").

The training NRO (CMake BO1_SWITCH_PGO=generate) writes sdmc:/switch/bo1zm/pgo/bo1_pgo_<N>.stream, one per session
(src/platform/switch/switch_pgo.cpp). Copy those files to the PC that built it and run:

  tools/switch_pgo_merge.py <training build folder> <stream>... [--force]

gcov-tool merge-stream writes each object's counts to the .gcda path the training build recorded: its
BO1_SWITCH_PGO_DIR (the training build folder's pgo/ by default). merge-stream ADDS to .gcda files already there, so
this refuses a folder that already has some, unless --force (several sessions merged in two goes). A stream older than
the training ELF comes from another build and is refused: its functions would not match.

The stream API writes every object's summary as zero (runs 0, sum_max 0), where libgcov's exit dump writes runs = 1
and sum_max = the largest arc count of the program; -fprofile-use derives its hot and never-run thresholds from them.
This then adds the number of sessions to runs and writes sum_max = the largest arc count over every file.
It also writes source_dir.txt there: GCC matches a profile by each source file's path, so only sources compiled
from that same folder can use it. --install DIR copies the result where tools/make_dist.sh reads it
(~/.cache/bo1zm-pgo/switch). Or configure an optimised build with -DBO1_SWITCH_PGO=use -DBO1_SWITCH_PGO_DIR=<folder>.
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import time

GCOV_TOOL = os.path.join(os.environ.get('DEVKITPRO', '/opt/devkitpro'), 'devkitA64', 'bin',
                         'aarch64-none-elf-gcov-tool')
MAGIC = 0x67636461  # 'gcda', little-endian target
TAG_SUMMARY = 0xA1000000
TAG_ARCS = 0x01A10000


def records(data):
    """(tag, data offset, data length) of each record after the 16-byte header."""
    pos = 16
    while pos + 8 <= len(data):
        tag, length = struct.unpack_from('<Ii', data, pos)
        if length < 0:  # counters that are all zero: minus their count, and no data
            yield tag, pos + 8, 0
            pos += 8
            continue
        yield tag, pos + 8, length
        pos += 8 + length


def training_build(build):
    """The training build's profile folder and the source folder it compiled."""
    cache = os.path.join(build, 'CMakeCache.txt')
    text = open(cache, encoding='utf-8', errors='replace').read()
    if not re.search(r'^BO1_SWITCH_PGO:STRING=generate$', text, re.M):
        sys.exit('%s is not a training build (BO1_SWITCH_PGO=generate)' % build)
    m = re.search(r'^BO1_SWITCH_PGO_DIR:PATH=(.*)$', text, re.M)
    src = re.search(r'^CMAKE_HOME_DIRECTORY:INTERNAL=(.*)$', text, re.M)
    return m.group(1).strip(), src.group(1).strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('build', help='the training build folder (BO1_SWITCH_PGO=generate)')
    ap.add_argument('streams', nargs='+', help='bo1_pgo_<N>.stream files from the SD card')
    ap.add_argument('--force', action='store_true', help='merge into .gcda files already there')
    ap.add_argument('--install', metavar='DIR', help='then copy the profile there, replacing what it held '
                    '(tools/make_dist.sh reads ~/.cache/bo1zm-pgo/switch)')
    args = ap.parse_args()

    out, source_dir = training_build(args.build)
    elf = os.path.join(args.build, 'Release', 'BO1Zombies.elf')
    if not os.path.exists(GCOV_TOOL):
        sys.exit('gcov-tool not found: ' + GCOV_TOOL)
    built = os.path.getmtime(elf) if os.path.exists(elf) else None
    for path in args.streams:
        with open(path, 'rb') as f:
            head = f.read(4)
        if len(head) < 4:
            sys.exit('%s is empty' % path)
        stamp = os.path.getmtime(path)
        print('  %s: %.1f MB, written %s' % (path, os.path.getsize(path) / 1048576.0,
                                              time.strftime('%Y-%m-%d %H:%M', time.localtime(stamp))))
        if built and stamp < built:
            sys.exit('%s is older than the training ELF (%s): another build\'s counts' %
                     (path, time.strftime('%Y-%m-%d %H:%M', time.localtime(built))))
    os.makedirs(out, exist_ok=True)
    existing = [f for _, _, fs in os.walk(out) for f in fs if f.endswith('.gcda')]
    if existing and not args.force:
        sys.exit('%s already holds %d .gcda files: merge-stream would add to them (move them aside, or --force)'
                 % (out, len(existing)))
    for path in args.streams:
        print('merging %s' % path, flush=True)
        if subprocess.run([GCOV_TOOL, 'merge-stream', path]).returncode:
            sys.exit('gcov-tool merge-stream failed on ' + path)

    files = [os.path.join(d, f) for d, _, fs in os.walk(out) for f in fs if f.endswith('.gcda')]
    if not files:
        sys.exit('no .gcda file in %s after the merge: the streams name another folder' % out)
    top = 0
    for path in files:
        data = open(path, 'rb').read()
        if len(data) < 16 or struct.unpack_from('<I', data, 0)[0] != MAGIC:
            sys.exit('%s is not a little-endian .gcda file' % path)
        for tag, start, length in records(data):
            if tag == TAG_ARCS:
                for i in range(length // 8):
                    top = max(top, struct.unpack_from('<Q', data, start + 8 * i)[0])
    sum_max = min(top, 0xFFFFFFFF)
    patched = 0
    for path in files:
        data = bytearray(open(path, 'rb').read())
        for tag, start, length in records(data):
            if tag == TAG_SUMMARY and length >= 8:
                old_runs = struct.unpack_from('<I', data, start)[0]
                runs = old_runs + len(args.streams)  # the sessions merged before (--force) plus these
                struct.pack_into('<II', data, start, runs, sum_max)
                patched += 1
                break
        open(path, 'wb').write(data)
    print('%d .gcda files in %s: summary runs += %d, sum_max = %d; %d patched' %
          (len(files), out, len(args.streams), sum_max, patched))
    if patched != len(files):
        sys.exit('%d files had no summary record: check the format with %s-dump' %
                 (len(files) - patched, GCOV_TOOL[:-len('-tool')]))
    # GCC matches a function's profile by its source file's path as the compiler was given it: only a build of the
    # sources at this same path can use the profile (tools/make_dist.sh checks it).
    with open(os.path.join(out, 'source_dir.txt'), 'w') as f:
        f.write(source_dir + '\n')
    print('trained on the sources in %s' % source_dir)
    if args.install:
        os.makedirs(args.install, exist_ok=True)
        for f in os.listdir(args.install):
            if f.endswith('.gcda') or f == 'source_dir.txt':
                os.remove(os.path.join(args.install, f))
        for path in files + [os.path.join(out, 'source_dir.txt')]:
            shutil.copy2(path, args.install)
        print('installed in %s' % args.install)


if __name__ == '__main__':
    main()
