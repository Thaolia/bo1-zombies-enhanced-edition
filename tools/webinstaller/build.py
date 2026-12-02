#!/usr/bin/env python3
"""Build the installer's WebAssembly converters into tools/webinstaller/generated/.

    python3 tools/webinstaller/build.py [--dxsdk DIR]

- ffconv: CMake preset ffconv-wasm (tools/ffconv), giving generated/ffconv.mjs + ffconv.wasm;
- uam: tools/uam/build.sh wasm, giving generated/uam.mjs + uam.wasm + uam-LICENSE.txt.

Needs an active emsdk (source emsdk_env.sh: EMSDK set, emcc on the PATH), python3 with the clang bindings (ffconv's
layout tables) and mako (uam), meson, ninja, bison and flex, and the June 2010 DirectX SDK headers. Run it from an
ext4 copy of the tree under WSL2: from /mnt/c every header read waits on 9p.
"""
import argparse
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..', '..'))
OUT = os.path.join(HERE, 'generated')


def run(command, cwd):
    print('+', ' '.join(command), flush=True)
    subprocess.run(command, cwd=cwd, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--dxsdk', default='/mnt/c/SDKs/DXSDK_Jun10/DXSDK', help='June 2010 DirectX SDK root')
    opts = parser.parse_args()
    if not os.environ.get('EMSDK') or not shutil.which('emcc'):
        sys.exit('build.py: no active emsdk (source emsdk_env.sh first)')
    # emsdk_env.sh puts emsdk's own python first; the layout generator needs the system one (python3-clang).
    python = '/usr/bin/python3' if os.path.exists('/usr/bin/python3') else sys.executable

    ffconv = os.path.join(ROOT, 'tools', 'ffconv')
    run(['cmake', '--preset', 'ffconv-wasm', f'-DDXSDK_DIR={opts.dxsdk}', f'-DPython3_EXECUTABLE={python}'], ffconv)
    run(['cmake', '--build', '--preset', 'ffconv-wasm'], ffconv)
    run(['bash', os.path.join(ROOT, 'tools', 'uam', 'build.sh'), 'wasm'], ROOT)

    os.makedirs(OUT, exist_ok=True)
    for source in (os.path.join(ROOT, 'build', 'ffconv-wasm', 'ffconv.mjs'),
                   os.path.join(ROOT, 'build', 'ffconv-wasm', 'ffconv.wasm'),
                   os.path.join(ROOT, 'build', 'uam', 'wasm', 'uam.mjs'),
                   os.path.join(ROOT, 'build', 'uam', 'wasm', 'uam.wasm'),
                   os.path.join(ROOT, 'build', 'uam', 'wasm', 'uam-LICENSE.txt')):
        shutil.copy2(source, OUT)
        print(f'{os.path.join(OUT, os.path.basename(source))} ({os.path.getsize(source)} bytes)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
