#!/usr/bin/env python3
"""Serve the installer on this machine, with a Switch release beside it, as GitHub Pages serves it.

    python3 tools/webinstaller/serve.py [--release-zip BO1Zombies_<tag>_switch.zip] [--port 8000]

Without --release-zip it downloads the Switch package of the newest release on GitHub (pre-releases included). The
package is checked with check-release.mjs (Node 18 or newer) before it is served. Build generated/ first (build.py).
Then open http://127.0.0.1:PORT/ in Chrome or Edge (folder install and ZIP) or Firefox (ZIP).
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import urllib.request
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
REPOSITORY = 'Thaolia/bo1-zombies-enhanced-edition'
RELEASE = os.path.join(HERE, 'release')
SERVED_ZIP = os.path.join(RELEASE, 'BO1Zombies_switch.zip')


class Handler(SimpleHTTPRequestHandler):
    # Module workers and WebAssembly.compileStreaming need these types.
    extensions_map = {**SimpleHTTPRequestHandler.extensions_map, '.mjs': 'text/javascript', '.js': 'text/javascript',
                      '.wasm': 'application/wasm'}

    def end_headers(self):
        self.send_header('Cache-Control', 'no-cache')
        super().end_headers()


def latest_release():
    # The releases are pre-releases, which /releases/latest skips: take the newest published one.
    request = urllib.request.Request(f'https://api.github.com/repos/{REPOSITORY}/releases?per_page=10',
                                     headers={'Accept': 'application/vnd.github+json', 'User-Agent': 'bo1zm-installer'})
    with urllib.request.urlopen(request, timeout=30) as response:
        releases = [r for r in json.load(response) if not r.get('draft')]
    if not releases:
        sys.exit(f'serve.py: {REPOSITORY} has no published release')
    release = releases[0]
    assets = [a for a in release.get('assets', []) if a['name'].endswith('_switch.zip')]
    if len(assets) != 1:
        sys.exit(f'serve.py: release {release.get("tag_name")} has {len(assets)} Switch packages, expected one')
    print(f'Downloading {assets[0]["name"]} ({assets[0]["size"]} bytes)...', flush=True)
    temporary = SERVED_ZIP + '.part'
    with urllib.request.urlopen(assets[0]['browser_download_url'], timeout=300) as response, open(temporary, 'wb') as f:
        shutil.copyfileobj(response, f)
    downloads = [{'name': a['name'], 'size': a['size'], 'url': a['browser_download_url']} for a in release['assets']]
    return temporary, release['tag_name'], downloads


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--release-zip', help='serve this Switch package instead of the latest release\'s')
    parser.add_argument('--tag', help='with --release-zip: the release name the page shows')
    parser.add_argument('--port', type=int, default=8000)
    opts = parser.parse_args()
    for name in ('ffconv.mjs', 'ffconv.wasm', 'uam.mjs', 'uam.wasm'):
        if not os.path.isfile(os.path.join(HERE, 'generated', name)):
            sys.exit(f'serve.py: generated/{name} is missing: run build.py in an emsdk shell first')

    os.makedirs(RELEASE, exist_ok=True)
    if opts.release_zip:
        temporary, tag, downloads = SERVED_ZIP + '.part', opts.tag, []
        shutil.copyfile(opts.release_zip, temporary)
    else:
        temporary, tag, downloads = latest_release()
    subprocess.run(['node', os.path.join(HERE, 'check-release.mjs'), temporary], check=True)
    os.replace(temporary, SERVED_ZIP)
    with open(os.path.join(RELEASE, 'info.json'), 'w', encoding='utf-8') as f:
        json.dump({'tag': tag, 'assets': downloads}, f)

    with ThreadingHTTPServer(('127.0.0.1', opts.port), partial(Handler, directory=HERE)) as server:
        print(f'Open http://127.0.0.1:{server.server_port}/ (Ctrl+C to stop)', flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, subprocess.CalledProcessError) as error:
        sys.exit(f'serve.py: {error}')
