# Switch web installer

A web page that completes the Switch SD card folder from the player's own Black Ops (PC), with nothing to install:
the same job as `tools/switch_setup` (`Setup-Switch.bat`, `setup_switch.sh`), done in the browser. The player's game
files never leave their machine: the converters run in the page as WebAssembly, and the site holds no file of the
game.

Published at <https://thaolia.github.io/bo1-zombies-enhanced-edition/> by the *Installer pages* workflow
(`.github/workflows/installer-pages.yml`). French: [README.fr.md](README.fr.md).

## What the page does

1. The player picks their Black Ops folder (the one holding `BlackOps.exe`). The page checks for
   `localization.txt`, at least one `main/*.iwd` and `zone/<language>/*.ff`.
2. They pick where to write:
   - **Install to folder** (Chrome, Edge): a folder, normally the SD card's root. The page writes `switch/bo1zm/`
     there.
   - **Save as ZIP** (any browser): a ZIP64 written as it is made, through `showSaveFilePicker` where the browser has
     it, otherwise through a download streamed by a service worker (`sw.js`). The ZIP holds `switch/bo1zm/`.
3. It writes, in `setup_switch.ps1`'s order:
   1. `localization.txt` and `main/*.iwd` (copied);
   2. `zone/<dir>/*.ff`, the zombies zones converted by **ffconv** (`ffconv-worker.mjs`, one instance for the whole
      install, so the shaders of every zone gather in one pack); *Verify* (on by default) narrows each zone back
      and compares it with the retail one, as `ffconv --verify`;
   3. `shaders.pack`;
   4. `shaders.dksh`, every shader compiled by **uam** (`uam-worker.mjs`, a pool of workers, a fresh uam instance per
      shader on one memory per worker) and packed by `dkshpack.mjs` as `make_dksh_pack.py` does;
   5. the release's own files (`release.mjs`): the `.nro`, `mods/` and `main/playlists_sp.info`, the `.nro` last.

   A zone that fails, or a shader uam rejects, stops the install before the `.nro` is written: a partial folder
   has nothing to launch. A file of 4 GB or more is refused (FAT32).

The release package is the `BO1Zombies_<tag>_switch.zip` of a GitHub release, copied to the site as
`release/BO1Zombies_switch.zip` (the page cannot read another origin). `check-release.mjs` checks it before it is
served, with the page's own reader: a `.nro` titled "BO1 Zombies" under `switch/bo1zm/`, and nothing made from the
game (zones, `.iwd`, `.iwi`, `shaders.*`, `localization.txt`, the generated `unlimitedpap` script).

## Files

| File | Role |
|---|---|
| `index.html`, `style.css`, `app.js` | the page and its flow |
| `ffconv-worker.mjs` | drives `generated/ffconv.mjs` (zones read through WORKERFS, written to MEMFS) |
| `uam-worker.mjs`, `uam-compiler.mjs` | compile one shader at a time with `generated/uam.mjs` |
| `dkshpack.mjs` | reads `BO1GLSL1` (`shaders.pack`), writes `BO1DKSH1` (`shaders.dksh`) |
| `release.mjs` | reads the release ZIP (stored or deflate), checks the `.nro` |
| `zip-writer.mjs` | the streamed ZIP64 writer (stored entries, data descriptors) |
| `sw.js` | the service worker behind the streamed download |
| `build.py` | builds `generated/` (WebAssembly ffconv and uam) |
| `serve.py` | serves the page and a release on this machine, as the site does |
| `check-release.mjs` | checks a release package before it is served |

`generated/` and `release/` are build outputs (`.gitignore`).

## Building and trying it

Needs [emsdk](https://emscripten.org/docs/getting_started/downloads.html) 4.0.20 activated, python3 with the clang
bindings and mako, meson, ninja, bison, flex, MinGW-w64 (the layout tables parse the i686 structs), the June 2010
DirectX SDK headers and Node 18 or newer. Under WSL2, run it from an ext4 copy of the tree.

    source ~/emsdk/emsdk_env.sh
    python3 tools/webinstaller/build.py [--dxsdk DIR]
    python3 tools/webinstaller/serve.py [--release-zip BO1Zombies_<tag>_switch.zip] [--port 8000]

then open <http://127.0.0.1:8000/>. Without `--release-zip`, `serve.py` downloads the switch package of the newest
published release.

## How the WebAssembly builds are kept honest

- **ffconv** (preset `ffconv-wasm`, `tools/ffconv/CMakeLists.txt`) is the same code as `ffconv.exe`, compiled
  through the posix shim for `wasm32-unknown-emscripten`. Its build runs `layouts.py --check-wasm32`: every one of
  the 241 streamed retail types must lay out on wasm32 exactly as on i686 (the reference the tables are generated
  from), or the build fails. On a full install it writes the same 65 zones as `ffconv.exe --verify --game`, byte
  for byte, and the same `shaders.pack` (`ffconv.exe` compiles MojoShader with SSE math, see `docs/PORTING.md`).
  `tests/webinstaller/ffconv_node.mjs` runs it under Node on an install to compare.
- **uam** (`tools/uam/build.sh wasm`, v1.1.0 as the Windows and Linux uams) runs a fresh instance per shader from one
  compiled module, so two runs give the same bytes. Under Node it compiled the 13 704 shaders with no rejection
  (219 s, 7 workers). The instances of a worker share one memory, zeroed before each: a memory per instance ran Edge
  out of address space ("Cannot allocate Wasm memory for new instance"). The shared memory gives the same bytes as
  fresh ones (checked on 200 shaders, one worker and seven). As with `uam.exe`, some shaders differ from the native
  Linux uam's by a few bytes of the same size (uam's output depends on its heap addresses); the console is the
  judge.
- `tests/webinstaller/modules_test.mjs` checks the release reader, the ZIP64 writer (with `--big`, an entry of
  4.5 GB) and the DKSH writer (byte for byte against `make_dksh_pack.py`'s pack).
- `tests/webinstaller/dksh_node.mjs` compiles a `shaders.pack` with the worker pool under Node.

## Publishing

The *Release* workflow republishes the site by itself once the release exists (its `pages` job calls
`installer-pages.yml` with the release's tag): the page always installs the newest release. *Actions > Installer
pages > Run workflow* runs it by hand, optionally with an older tag. The repository's Pages source must be *GitHub
Actions*; until it is, the `pages` job fails and the release itself is unaffected. The workflow builds `generated/`,
downloads the release's switch package, checks it, refuses a site holding any file of the game, and deploys.

The page also links to every package of that release (Windows, Linux, Switch, OpenBSD): `release/info.json` lists
them with GitHub's own download URLs. Only the Switch package is copied to the site; the others stay on GitHub. A
`gh-pages` branch holding the archives would do the same, but every clone of the repository would download them.

The architecture (a page converting in the browser, a service worker for the streamed ZIP, the release copied to
the same origin) follows [OpenBLOPS-NX](https://github.com/HDErick/OpenBLOPS-NX)'s installer; none of its code is
used here.
