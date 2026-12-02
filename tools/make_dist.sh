#!/bin/bash
# Build the port and package it as ready-to-copy folders and archives, from a source tree where setup.ps1 has copied
# the game into build/Release (README.md, "Packages"):
#   windows  BO1Zombies_windows/   the 64-bit client and dedicated server (Play.bat, Server.bat), zmclient.exe,
#                                  zmadmin.exe, ffconv.exe and glslang.exe (ZmClient compiles shaders.spv with it);
#                                  switch-tools\ (uam.exe, make_dksh_pack.py)
#   linux    BO1Zombies_linux/     the Linux client and dedicated server (play.sh, server.sh), zmclient, zmadmin,
#                                  ffconv.exe
#   switch   BO1Zombies_switch/    an SD card tree: switch/bo1zm/ with the .nro and its data
#   openbsd  BO1Zombies_openbsd/   the OpenBSD/amd64 client and dedicated server, one program for the release (8.0)
#                                  and one for -current (play.sh and server.sh pick the running system's), zmclient
#                                  and zmadmin (zipapps run by OpenBSD's python3; no ffconv)
#
#   tools/make_dist.sh [options] [windows] [linux] [switch] [openbsd]
#                    no platform: windows, linux and switch (openbsd needs its cross toolchain, see --openbsd-cross)
#
#   --out DIR        packages and archives                          default: build/dist
#   --work DIR       ext4 folder for the Linux and Switch builds    default: ~/.cache/bo1zm-dist
#   --game DIR       the game files setup.ps1 copied                 default: build/Release
#   --zones DIR      ffconv's output (zone/, shaders.pack)           default: build/zones64
#   --dxsdk DIR      June 2010 DirectX SDK root (Include/)           default: /mnt/c/SDKs/DXSDK_Jun10/DXSDK
#   --archive KIND   auto | zip | tar | none     auto: zip for windows and switch, tar.gz for linux and openbsd
#   --no-build       package what is built; fail if anything is missing or out of date
#   --no-game-data   packages without any file of the game, in BO1Zombies_<platform>_nodata/: on windows and
#                    linux the player installs them from their own Black Ops with ZmClient (Setup view); the
#                    switch one holds the .nro, mods/ and the tools that complete it from the player's own Black Ops
#                    (Setup-Switch.bat on Windows, setup_switch.sh on Linux: ffconv, uam, make_dksh_pack)
#   --bo2 DIR        your own Black Ops II extraction: its maps (docs/BO2_MAPS.md, "Running it": DIR/mods/mapkit/
#                    layouts/bo2_*.json and DIR/mods/mapkit/imports/; a native map also DIR/usermaps/<zone>/,
#                    DIR/main/maps/<zone>.d3dbsp and DIR/main/images/bo2_*.iwi, packed as main/iw_bo2maps.iwd), its weapons (docs/BO2_WEAPONS.md:
#                    the 64-bit DIR/mods/bo2weapons/mod.ff and DIR/mods/bo2weapons/images/), either or both. They
#                    go into the windows and linux packages, where ZmClient's Solo view offers them ("Mapkit :
#                    Nuketown (Black Ops II)", "Armes de Black Ops II"); game data, so not with --no-game-data
#   --dualwield DIR  your own build of mods/dualwield (tools/dualwield/dualwield_mod.py, from your copy of the
#                    "Relaxing Dual Wield" mod or from your game's zones alone): the 64-bit DIR/mod.ff (ffconv) and
#                    DIR/images/ (empty for the --retail build). It goes into every
#                    package's mods/dualwield, where ZmClient and the Switch menu offer it ("Armes doublées"); game
#                    data, so not with --no-game-data
#   --switch-pgo DIR the Switch NRO's PGO profile: the .gcda files tools/switch_pgo_merge.py made from a training
#                    NRO's streams (docs/PORTING.md, "Switch PGO"), trained on the same sources. Without one the NRO
#                    is built with LTO only           default: ~/.cache/bo1zm-pgo/switch when it holds .gcda files
#                    trained on --work's mirror (otherwise no PGO, with a warning)
#   --no-switch-pgo  the Switch NRO without a profile, even when the default folder has one
#   --switch-pgo-train  the Switch package gets the PGO training NRO instead (built in --work's switch-pgo-train/,
#                    from the same mirror as the optimised one: a profile only fits sources compiled from the path it
#                    was trained on). Then tools/switch_pgo_merge.py <work>/switch-pgo-train <streams> --install DIR
#   --openbsd-cross DIR  the OpenBSD cross toolchain's prefix (github.com/Thaolia/cross-compiler-openbsd: its
#                    install.sh, with the 8.0 and current sysroots and their sdl2 package in DIR/sysroot/<flavor>)
#                                                                    default: $OPENBSD_CROSS, else /opt/openbsd-cross
#   --jobs N         parallel jobs                                   default: the CPU count
#
# What it builds when needed (unless --no-build): the win64-msvc preset (Visual Studio, from WSL), the Linux and
# Switch programs (in --work, on ext4: from /mnt/c every header read waits on 9p), the converted zones when they are
# missing or older than the converter's sources (ffconv, about 6 minutes, from WSL), shaders.dksh when the
# shaders.pack it came from changed, ZmAdmin and ZmClient when their sources changed (Nuitka, or a zipapp for
# OpenBSD: tools/zmadmin/build.sh, tools/zmclient/build.sh), ffconv (shipped so that ZmClient converts the player's own zones), and uam.exe
# (tools/uam/build.sh: deko3d's shader compiler for Windows, for a Switch package's shaders.dksh made on Windows). The windows package
# and the conversion need WSL (they run Windows programs).
#
# The packages hold your own game files: keep them for your own devices, never publish them. Those made with
# --no-game-data hold none.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/build/dist"
WORK="${XDG_CACHE_HOME:-$HOME/.cache}/bo1zm-dist"
GAME="$ROOT/build/Release"
ZONES="$ROOT/build/zones64"
DXSDK="/mnt/c/SDKs/DXSDK_Jun10/DXSDK"
ARCHIVE=auto
BUILD=1
GAME_DATA=1
BO2=""
DUALWIELD=""
SWITCH_PGO="${XDG_CACHE_HOME:-$HOME/.cache}/bo1zm-pgo/switch"
SWITCH_PGO_SET=0
SWITCH_PGO_TRAIN=0
JOBS="$(nproc)"
OPENBSD_CROSS="${OPENBSD_CROSS:-/opt/openbsd-cross}"
# The release and -current: -current breaks the ABI between releases, so each gets its own program.
OPENBSD_FLAVORS=(8.0 current)
PLATFORMS=()
CMAKE_EXE="${CMAKE_EXE:-/mnt/c/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe}"
export DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"

usage() { awk 'NR > 1 && !/^#/ { exit } NR > 1 { sub(/^# ?/, ""); print }' "$0"; exit "${1:-0}"; }
die() { echo "make_dist: $*" >&2; exit 1; }
step() { echo; echo "== $*"; }
abspath() { mkdir -p "$1" && (cd "$1" && pwd); }

while [ $# -gt 0 ]; do
    case "$1" in
    windows | linux | switch | openbsd) PLATFORMS+=("$1") ;;
    all) PLATFORMS+=(windows linux switch) ;;
    --out) OUT="$2"; shift ;;
    --work) WORK="$2"; shift ;;
    --game) GAME="$2"; shift ;;
    --zones) ZONES="$2"; shift ;;
    --dxsdk) DXSDK="$2"; shift ;;
    --archive) ARCHIVE="$2"; shift ;;
    --no-build) BUILD=0 ;;
    --no-game-data) GAME_DATA=0 ;;
    --bo2) BO2="$2"; shift ;;
    --dualwield) DUALWIELD="$2"; shift ;;
    --switch-pgo) SWITCH_PGO="$2"; SWITCH_PGO_SET=1; shift ;;
    --no-switch-pgo) SWITCH_PGO="" ;;
    --switch-pgo-train) SWITCH_PGO_TRAIN=1 ;;
    --openbsd-cross) OPENBSD_CROSS="$2"; shift ;;
    --jobs) JOBS="$2"; shift ;;
    -h | --help) usage ;;
    *) echo "make_dist: unknown argument: $1" >&2; usage 2 ;;
    esac
    shift
done
[ ${#PLATFORMS[@]} -gt 0 ] || PLATFORMS=(windows linux switch)
mapfile -t PLATFORMS < <(printf '%s\n' "${PLATFORMS[@]}" | awk '!seen[$0]++')
case "$ARCHIVE" in auto | zip | tar | none) ;; *) die "--archive takes auto, zip, tar or none" ;; esac
wants() { local p; for p in "${PLATFORMS[@]}"; do [ "$p" = "$1" ] && return 0; done; return 1; }
# A package without game data takes another folder: one that held the game files would keep them.
SUFFIX=""
if [ "$GAME_DATA" = 0 ]; then
    SUFFIX="_nodata"
fi
if [ -n "$BO2" ]; then
    [ "$GAME_DATA" = 1 ] || die "--bo2 is game data (Black Ops II's map, extracted): not with --no-game-data"
    BO2="$(cd "$BO2" && pwd)" || die "--bo2: no folder $BO2"
    BO2_MAPS=0; BO2_WEAPONS=0
    if ls "$BO2"/mods/mapkit/layouts/bo2_*.json > /dev/null 2>&1 && [ -d "$BO2/mods/mapkit/imports" ]; then BO2_MAPS=1; fi
    if [ -f "$BO2/mods/bo2weapons/mod.ff" ] && [ -d "$BO2/mods/bo2weapons/images" ]; then BO2_WEAPONS=1; fi
    [ $BO2_MAPS = 1 ] || [ $BO2_WEAPONS = 1 ] ||
        die "--bo2: neither mods/mapkit/layouts/bo2_*.json with mods/mapkit/imports/ (docs/BO2_MAPS.md) nor mods/bo2weapons/mod.ff with mods/bo2weapons/images/ (docs/BO2_WEAPONS.md) in $BO2"
fi
if [ -n "$DUALWIELD" ]; then
    [ "$GAME_DATA" = 1 ] || die "--dualwield is game data (the mod's weapons, rebuilt): not with --no-game-data"
    DUALWIELD="$(cd "$DUALWIELD" && pwd)" || die "--dualwield: no folder $DUALWIELD"
    [ -f "$DUALWIELD/mod.ff" ] && [ -d "$DUALWIELD/images" ] ||
        die "--dualwield: no mod.ff with images/ in $DUALWIELD (mods/dualwield/README.md)"
    head -c 8 "$DUALWIELD/mod.ff" | grep -q IWffs100 ||
        die "--dualwield: $DUALWIELD/mod.ff is not ffconv's 64-bit zone (IWffs100)"
fi

# The Switch PGO profile: a folder given with --switch-pgo must hold one; the default folder is used when it does.
if [ -n "$SWITCH_PGO" ]; then
    if [ -d "$SWITCH_PGO" ] && ls "$SWITCH_PGO"/*.gcda > /dev/null 2>&1; then
        SWITCH_PGO="$(cd "$SWITCH_PGO" && pwd)"
    elif [ "$SWITCH_PGO_SET" = 1 ]; then
        die "--switch-pgo: no .gcda file in $SWITCH_PGO (tools/switch_pgo_merge.py)"
    else
        SWITCH_PGO=""
    fi
fi

OUT="$(abspath "$OUT")"
WORK="$(abspath "$WORK")"
SWDIR="$WORK/switch"
if [ "$SWITCH_PGO_TRAIN" = 1 ]; then
    SWDIR="$WORK/switch-pgo-train"
    SWITCH_PGO=""
fi
# GCC checks each function's profile against its source file's path as the compiler was given it: a profile trained
# on sources elsewhere than this mirror matches nothing (every function "source locations have changed"), and the NRO
# would silently have none. switch_pgo_merge.py writes the training path beside the profile. A profile given with
# --switch-pgo must fit; the default folder's is skipped when it does not, and the NRO is built without PGO.
pgo_unusable() {
    [ "$SWITCH_PGO_SET" = 1 ] && die "--switch-pgo: $1"
    wants switch && echo "switch: no PGO, the default profile does not fit: $1" >&2
    SWITCH_PGO=""
}
if [ -n "$SWITCH_PGO" ]; then
    if [ ! -f "$SWITCH_PGO/source_dir.txt" ]; then
        pgo_unusable "$SWITCH_PGO has no source_dir.txt (tools/switch_pgo_merge.py writes it): its training sources are unknown"
    else
        pgo_source="$(cat "$SWITCH_PGO/source_dir.txt")"
        [ "$pgo_source" = "$WORK/src" ] ||
            pgo_unusable "the profile in $SWITCH_PGO was trained on sources at $pgo_source, this build compiles $WORK/src: GCC would match none of it. Build with --work $(dirname "$pgo_source"), or train again with --switch-pgo-train"
    fi
fi
LOGS="$OUT/logs"
mkdir -p "$LOGS"
VERSION="$(git -C "$ROOT" describe --always --dirty 2>/dev/null || echo unknown)"

# A step's full output goes to its log; on failure the tail is shown.
run_logged() {
    local name="$1"; shift
    if ! "$@" > "$LOGS/$name.log" 2>&1; then
        tail -30 "$LOGS/$name.log" >&2
        die "$name failed (full log: $LOGS/$name.log)"
    fi
}

have_wsl() { [ -e /proc/sys/fs/binfmt_misc/WSLInterop ] && command -v wslpath > /dev/null; }

# ---------------------------------------------------------------- inputs
if [ "$GAME_DATA" = 1 ]; then
    [ -f "$GAME/localization.txt" ] && ls "$GAME"/main/*.iwd > /dev/null 2>&1 ||
        die "no game files in $GAME: run setup.ps1 first (or pass --game)"
fi

# The zones are stale when a converter source is newer than their shaders.pack: the pack must match the engine's
# shader interface (input locations, constant layout), or the renderers read the wrong inputs.
FFCONV_INPUTS=("$ROOT/tools/ffconv/src" "$ROOT/tools/ffconv/CMakeLists.txt" "$ROOT/tools/ffconv/gen/layouts.py"
    "$ROOT/tools/ffconv/gen/transform_db_load.py" "$ROOT/src/database/db_load.cpp" "$ROOT/src/database/db_ff64.h"
    "$ROOT/src/gfx_d3d9emu/shader_pack.h")
zones_state() {
    [ -d "$ZONES/zone" ] && [ -f "$ZONES/shaders.pack" ] || { echo missing; return; }
    if [ -n "$(find "${FFCONV_INPUTS[@]}" -type f -not -path '*/__pycache__/*' -newer "$ZONES/shaders.pack" -print -quit)" ]; then
        echo stale
    else
        echo ok
    fi
}

# ffconv.exe goes in the windows and linux packages too: ZmClient converts the player's zones with the converter
# built from the same sources as the program, so both agree on the stream and the shader interface.
FFCONV_EXE="$ROOT/build/ffconv/ffconv.exe"
build_ffconv() {
    [ -n "${FFCONV_BUILT:-}" ] && return
    step "ffconv: building the converter"
    if [ ! -f "$ROOT/build/ffconv/CMakeCache.txt" ]; then
        run_logged ffconv-configure bash -c "cd '$ROOT/tools/ffconv' && cmake --preset ffconv"
    fi
    run_logged ffconv-build bash -c "cd '$ROOT/tools/ffconv' && cmake --build --preset ffconv -j '$JOBS'"
    FFCONV_BUILT=1
}

convert_zones() {
    have_wsl || die "the zone conversion runs ffconv.exe and needs WSL; convert on a Windows PC, then pass --zones"
    build_ffconv
    local next="$ZONES.new"
    rm -rf "$next"
    mkdir -p "$next"
    step "ffconv: converting the zombies zones (about 6 minutes)"
    # < /dev/null: a Windows program run from WSL otherwise reads the caller's stdin.
    run_logged ffconv-run "$ROOT/build/ffconv/ffconv.exe" --verify --game "$(wslpath -w "$GAME")" \
        --out "$(wslpath -w "$next")" < /dev/null
    tail -3 "$LOGS/ffconv-run.log"
    if command -v glslangValidator > /dev/null; then
        step "ffconv: validating shaders.pack with glslangValidator"
        run_logged shader-check python3 "$ROOT/tools/ffconv/gen/check_shader_pack.py" "$next/shaders.pack" --jobs "$JOBS"
        tail -1 "$LOGS/shader-check.log"
    else
        echo "glslangValidator not found: shaders.pack not validated"
    fi
    # Swap only once the new zones passed, so a failed run leaves the old ones in place.
    rm -rf "$ZONES.old"
    [ -e "$ZONES" ] && mv "$ZONES" "$ZONES.old"
    mv "$next" "$ZONES"
    rm -rf "$ZONES.old"
}

if [ "$GAME_DATA" = 1 ]; then
    step "zones: $ZONES"
    state="$(zones_state)"
    case "$state" in
    ok) echo "up to date" ;;
    *)
        [ "$BUILD" = 1 ] || die "zones are $state in $ZONES (run without --no-build to convert them)"
        echo "$state: converting"
        convert_zones
        ;;
    esac
fi
if wants windows || wants linux; then
    [ "$BUILD" = 1 ] && build_ffconv
    [ -f "$FFCONV_EXE" ] || die "ffconv not found: $FFCONV_EXE (run without --no-build to build it)"
fi

# ---------------------------------------------------------------- builds
mirror_sources() {
    # Every build here reads the same snapshot of the tree.
    [ -n "${MIRRORED:-}" ] && return
    rsync -a --delete --exclude=/build/ --exclude=/.git/ --exclude=/docs/ --exclude=/images/ "$ROOT/" "$WORK/src/"
    MIRRORED=1
}

launcher_flags() {
    command -v ccache > /dev/null && echo "-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache"
    return 0
}

build_windows() {
    have_wsl || die "the windows package builds with Visual Studio and needs WSL"
    case "$ROOT" in /mnt/?/*) ;; *) die "the windows build needs the sources on a Windows drive (/mnt/c/...), not $ROOT" ;; esac
    [ -x "$CMAKE_EXE" ] || die "Visual Studio's cmake.exe not found (set CMAKE_EXE): $CMAKE_EXE"
    step "windows: building win64-msvc"
    if [ ! -f "$ROOT/build/win64-msvc/CMakeCache.txt" ]; then
        run_logged win64-configure bash -c "cd '$ROOT' && '$CMAKE_EXE' --preset win64-msvc -DDXSDK_DIR='$(wslpath -m "$DXSDK")'"
    fi
    run_logged win64-build bash -c "cd '$ROOT' && '$CMAKE_EXE' --build --preset win64-msvc-release"
    grep -a 'BO1Zombies.vcxproj ->' "$LOGS/win64-build.log" | tail -1 || true
}

build_linux() {
    step "linux: building in $WORK/linux"
    mirror_sources
    if [ ! -f "$WORK/linux/build.ninja" ]; then
        # shellcheck disable=SC2046
        run_logged linux-configure cmake -S "$WORK/src" -B "$WORK/linux" -G Ninja -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DDXSDK_DIR="$DXSDK" $(launcher_flags)
    fi
    run_logged linux-build ninja -C "$WORK/linux" -j "$JOBS" BO1Zombies
    echo "built $WORK/linux/Release/BO1Zombies"
}

openbsd_tool() { echo "$OPENBSD_CROSS/bin/x86_64-unknown-openbsd$1-$2"; } # <flavor> <tool>

build_openbsd() {
    local f sysroot
    [ -f "$OPENBSD_CROSS/share/openbsd-cross/openbsd-toolchain.cmake" ] ||
        die "no OpenBSD cross toolchain in $OPENBSD_CROSS (pass --openbsd-cross or set OPENBSD_CROSS)"
    mirror_sources
    for f in "${OPENBSD_FLAVORS[@]}"; do
        step "openbsd $f: building in $WORK/openbsd-$f"
        sysroot="$("$(openbsd_tool "$f" sysroot)")" || die "no OpenBSD $f sysroot in $OPENBSD_CROSS/sysroot/$f"
        [ -f "$sysroot/usr/local/lib/cmake/SDL2/sdl2-config.cmake" ] ||
            die "no sdl2 package in the OpenBSD $f sysroot: openbsd-pkg-fetch --sysroot $sysroot sdl2"
        if [ ! -f "$WORK/openbsd-$f/build.ninja" ]; then
            # shellcheck disable=SC2046
            run_logged "openbsd-$f-configure" cmake -S "$WORK/src" -B "$WORK/openbsd-$f" -G Ninja \
                -DCMAKE_BUILD_TYPE=Release -DOPENBSD_FLAVOR="$f" \
                -DCMAKE_TOOLCHAIN_FILE="$OPENBSD_CROSS/share/openbsd-cross/openbsd-toolchain.cmake" \
                -DSDL2_DIR="$sysroot/usr/local/lib/cmake/SDL2" -DDXSDK_DIR="$DXSDK" $(launcher_flags)
        fi
        run_logged "openbsd-$f-build" ninja -C "$WORK/openbsd-$f" -j "$JOBS" BO1Zombies
        echo "built $WORK/openbsd-$f/Release/BO1Zombies"
    done
}

build_switch() {
    [ -f "$DEVKITPRO/cmake/Switch.cmake" ] || die "devkitPro not found in $DEVKITPRO (set DEVKITPRO)"
    step "switch: building in $SWDIR"
    mirror_sources
    if [ ! -f "$SWDIR/build.ninja" ]; then
        # shellcheck disable=SC2046
        run_logged switch-configure cmake -S "$WORK/src" -B "$SWDIR" -G Ninja -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/Switch.cmake" -DDXSDK_DIR="$DXSDK" $(launcher_flags)
    fi
    # The profile is a cache option, given at every build so that switching it on or off takes. Ninja does not track
    # the .gcda files: a different profile than the last build's recompiles everything.
    local pgo_mode="" pgo_id="none"
    if [ "$SWITCH_PGO_TRAIN" = 1 ]; then
        pgo_mode=generate
        pgo_id="training"
    elif [ -n "$SWITCH_PGO" ]; then
        pgo_mode=use
        pgo_id="$(cd "$SWITCH_PGO" && find . -name '*.gcda' -print0 | sort -z | xargs -0 md5sum | md5sum | cut -d' ' -f1)"
    fi
    if [ "$pgo_mode" = generate ]; then
        # GCC instruments before its inliner: the training build needs no LTO. Its .gcda names point into its own pgo/.
        run_logged switch-pgo-configure cmake "$SWDIR" -DBO1_SWITCH_PGO=generate -DBO1_SWITCH_LTO=OFF \
            -DBO1_SWITCH_PGO_DIR="$SWDIR/pgo"
    else
        run_logged switch-pgo-configure cmake "$SWDIR" -DBO1_SWITCH_PGO="$pgo_mode" ${SWITCH_PGO:+-DBO1_SWITCH_PGO_DIR="$SWITCH_PGO"}
    fi
    if [ "$(cat "$SWDIR/pgo.profile" 2>/dev/null)" != "$pgo_id" ]; then
        echo "switch: PGO profile $pgo_id (was $(cat "$SWDIR/pgo.profile" 2>/dev/null || echo unknown)): full rebuild"
        ninja -C "$SWDIR" -t clean > /dev/null
    fi
    run_logged switch-build ninja -C "$SWDIR" -j "$JOBS" BO1Zombies
    echo "$pgo_id" > "$SWDIR/pgo.profile"
    echo "built $SWDIR/Release/BO1Zombies.nro ($(cat "$SWDIR/romfs/build.txt"))"
}

# shaders.dksh is uam's compilation of shaders.pack; the md5s of the pack, the tool and uam that made it are kept
# beside it, so a change to any of them compiles it again.
build_dksh() {
    local dir="$WORK/dksh" md5
    md5="$(cat "$ZONES/shaders.pack" "$ROOT/tools/ffconv/gen/make_dksh_pack.py" "$DEVKITPRO/tools/bin/uam" | md5sum | cut -d' ' -f1)"
    if [ -f "$dir/shaders.dksh" ] && [ "$(cat "$dir/shaders.dksh.from" 2>/dev/null)" = "$md5" ]; then
        echo "shaders.dksh up to date"
        return
    fi
    [ "$BUILD" = 1 ] || die "shaders.dksh is missing or older than shaders.pack (run without --no-build)"
    [ -x "$DEVKITPRO/tools/bin/uam" ] || die "uam not found in $DEVKITPRO/tools/bin (devkitPro's deko3d tools)"
    step "switch: compiling shaders.dksh with uam"
    mkdir -p "$dir"
    cp "$ZONES/shaders.pack" "$dir/shaders.pack"
    run_logged dksh python3 "$ROOT/tools/ffconv/gen/make_dksh_pack.py" "$dir/shaders.pack" "$dir/shaders.dksh.tmp" \
        --jobs "$JOBS"
    local summary
    summary="$(grep -a 'rejected by uam' "$LOGS/dksh.log" | tail -1 || true)"
    echo "$summary"
    # A shader uam rejects makes the deko3d backend skip every draw that needs it: missing walls on the console.
    case "$summary" in *" 0 rejected by uam"*) ;; *) die "uam rejected shaders (log: $LOGS/dksh.log)" ;; esac
    mv "$dir/shaders.dksh.tmp" "$dir/shaders.dksh"
    echo "$md5" > "$dir/shaders.dksh.from"
}

# shaders.spv is glslang's compilation of shaders.pack to SPIR-V, for the Vulkan backend (docs/VULKAN.md; win64:
# r_mod_gfxApi vulkan, Linux: BO1_GFX_BACKEND=vulkan); kept up to date as shaders.dksh is.
build_spirv() {
    local dir="$WORK/spirv" md5 glslang
    glslang="$(command -v glslangValidator)" || die "glslangValidator not found (shaders.spv for Vulkan)"
    command -v spirv-val > /dev/null || die "spirv-val not found (shaders.spv for Vulkan)"
    md5="$(cat "$ZONES/shaders.pack" "$ROOT/tools/ffconv/gen/make_spirv_pack.py" \
        "$ROOT/tools/zmclient/zmclient/spirvpack.py" "$glslang" | md5sum | cut -d' ' -f1)"
    if [ -f "$dir/shaders.spv" ] && [ "$(cat "$dir/shaders.spv.from" 2>/dev/null)" = "$md5" ]; then
        echo "shaders.spv up to date"
        return
    fi
    [ "$BUILD" = 1 ] || die "shaders.spv is missing or older than shaders.pack (run without --no-build)"
    step "vulkan: compiling shaders.spv with glslang"
    mkdir -p "$dir"
    run_logged spirv python3 "$ROOT/tools/ffconv/gen/make_spirv_pack.py" "$ZONES/shaders.pack" "$dir/shaders.spv.tmp" \
        --jobs "$JOBS"
    tail -1 "$LOGS/spirv.log"
    mv "$dir/shaders.spv.tmp" "$dir/shaders.spv"
    echo "$md5" > "$dir/shaders.spv.from"
}

need() { [ -e "$1" ] || die "$2 not found: $1 (run without --no-build to build it)"; }

# Nuitka cannot cross-compile: OpenBSD gets a zipapp of the sources, run by its own python3.
zm_builder() { [ "$1" = openbsd ] && echo zipapp || echo Nuitka; }

# ZmAdmin (tools/zmadmin, the server's admin console) is built again when one of its files is newer than the binary.
ZMADMIN_VERSION="$(sed -n 's/^__version__ = "\(.*\)"/\1/p' "$ROOT/tools/zmadmin/zmadmin/__init__.py")"
build_zmadmin() { # <linux|windows|openbsd> <binary>
    if [ -f "$2" ] && [ -z "$(find "$ROOT/tools/zmadmin" -type f \( -name '*.py' -o -name build.sh \) -not -path '*/__pycache__/*' -newer "$2" -print -quit)" ]; then
        echo "zmadmin ($1) up to date"
        return
    fi
    [ "$BUILD" = 1 ] || die "zmadmin for $1 is missing or older than tools/zmadmin: $2 (run without --no-build)"
    [ "$1" != windows ] || have_wsl || die "zmadmin.exe builds with the Windows Python and Visual Studio and needs WSL"
    step "$1: building zmadmin ($(zm_builder "$1"))"
    run_logged "zmadmin-$1" env ZMADMIN_WORK="$WORK/zmadmin" "$ROOT/tools/zmadmin/build.sh" "$1"
    tail -1 "$LOGS/zmadmin-$1.log"
}

# ZmClient (tools/zmclient, the client's launcher) imports ZmAdmin's package: a change in either rebuilds it.
ZMCLIENT_VERSION="$(sed -n 's/^__version__ = "\(.*\)"/\1/p' "$ROOT/tools/zmclient/zmclient/__init__.py")"
build_zmclient() { # <linux|windows|openbsd> <binary>
    if [ -f "$2" ] && [ -z "$(find "$ROOT/tools/zmclient" "$ROOT/tools/zmadmin/zmadmin" -type f \( -name '*.py' -o -name build.sh \) -not -path '*/__pycache__/*' -newer "$2" -print -quit)" ]; then
        echo "zmclient ($1) up to date"
        return
    fi
    [ "$BUILD" = 1 ] || die "zmclient for $1 is missing or older than its sources: $2 (run without --no-build)"
    [ "$1" != windows ] || have_wsl || die "zmclient.exe builds with the Windows Python and Visual Studio and needs WSL"
    step "$1: building zmclient ($(zm_builder "$1"))"
    run_logged "zmclient-$1" env ZMCLIENT_WORK="$WORK/zmclient" "$ROOT/tools/zmclient/build.sh" "$1"
    tail -1 "$LOGS/zmclient-$1.log"
}

# glslang.exe, Khronos' 16.6.0 release (the version the builds embed SPIR-V with), goes in the Windows package with its
# licence: ZmClient compiles the player's shaders.pack to shaders.spv with it (tools/zmclient/zmclient/spirvpack.py).
# The release CI puts it in build/glslang/windows; a PC has it where the CMake build finds it.
GLSLANG_WIN="$ROOT/build/glslang/windows/glslang.exe"
[ -f "$GLSLANG_WIN" ] || GLSLANG_WIN=/mnt/c/SDKs/glslang-16.6.0/bin/glslang.exe
# The Linux package carries the same release's Linux glslang, so a player needs no glslang-tools (whose version varies
# with the distribution). The release CI puts it in build/glslang/linux (tools/ci/install_glslang.sh); without it the
# package is made without, and ZmClient falls back on the system's glslang.
GLSLANG_LINUX="$ROOT/build/glslang/linux/glslang"

# uam (tools/uam/build.sh) is built again when its build script is newer than the binary.
UAM_EXE="$ROOT/build/uam/windows/uam.exe"
UAM_LINUX="$ROOT/build/uam/linux/uam"
build_uam() { # <windows|linux> <binary>
    if [ -f "$2" ] && [ ! "$ROOT/tools/uam/build.sh" -nt "$2" ]; then
        echo "uam ($1) up to date"
        return
    fi
    [ "$BUILD" = 1 ] || die "uam for $1 is missing or older than tools/uam/build.sh: $2 (run without --no-build)"
    step "$1: building uam"
    run_logged "uam-$1" env UAM_WORK="$WORK/uam" "$ROOT/tools/uam/build.sh" "$1"
    tail -1 "$LOGS/uam-$1.log"
}

# make_dksh_pack.exe (tools/switch_setup/build.sh, Nuitka) is built again when its source or build script is newer.
DKSH_TOOL_EXE="$ROOT/build/switch_setup/windows/make_dksh_pack.exe"
build_dksh_tool() {
    if [ -f "$DKSH_TOOL_EXE" ] && [ ! "$ROOT/tools/ffconv/gen/make_dksh_pack.py" -nt "$DKSH_TOOL_EXE" ] \
        && [ ! "$ROOT/tools/switch_setup/build.sh" -nt "$DKSH_TOOL_EXE" ]; then
        echo "make_dksh_pack.exe up to date"
        return
    fi
    [ "$BUILD" = 1 ] || die "make_dksh_pack.exe is missing or out of date: $DKSH_TOOL_EXE (run without --no-build)"
    have_wsl || die "make_dksh_pack.exe builds with the Windows Python and Visual Studio and needs WSL"
    step "switch: building make_dksh_pack.exe with Nuitka"
    run_logged dksh-tool "$ROOT/tools/switch_setup/build.sh"
    tail -1 "$LOGS/dksh-tool.log"
}

if wants windows; then
    [ "$BUILD" = 1 ] && build_windows
    build_uam windows "$UAM_EXE"
    need "$ROOT/build/win64-msvc/Release/BO1Zombies.exe" "the win64 program"
    build_zmadmin windows "$ROOT/build/zmadmin/windows/zmadmin.exe"
    build_zmclient windows "$ROOT/build/zmclient/windows/zmclient.exe"
fi
if wants linux; then
    [ "$BUILD" = 1 ] && build_linux
    need "$WORK/linux/Release/BO1Zombies" "the Linux program"
    build_zmadmin linux "$ROOT/build/zmadmin/linux/zmadmin"
    build_zmclient linux "$ROOT/build/zmclient/linux/zmclient"
fi
if { wants windows || wants linux || wants openbsd; } && [ "$GAME_DATA" = 1 ]; then
    build_spirv
fi
if wants openbsd; then
    [ "$BUILD" = 1 ] && build_openbsd
    for f in "${OPENBSD_FLAVORS[@]}"; do need "$WORK/openbsd-$f/Release/BO1Zombies" "the OpenBSD $f program"; done
    build_zmadmin openbsd "$ROOT/build/zmadmin/openbsd/zmadmin"
    build_zmclient openbsd "$ROOT/build/zmclient/openbsd/zmclient"
fi
if wants switch; then
    [ "$BUILD" = 1 ] && build_switch
    need "$SWDIR/Release/BO1Zombies.nro" "the Switch program"
    # shaders.dksh is compiled from the game's shaders: none without the game data, whose package carries the tools
    # that compile it on the player's PC instead
    if [ "$GAME_DATA" = 1 ]; then
        build_dksh
    else
        [ "$BUILD" = 1 ] && build_ffconv
        [ -f "$FFCONV_EXE" ] || die "ffconv not found: $FFCONV_EXE (run without --no-build to build it)"
        build_uam windows "$UAM_EXE"
        build_uam linux "$UAM_LINUX"
        build_dksh_tool
    fi
fi

# ---------------------------------------------------------------- packages
# Copies are incremental (rsync): packaging again after a rebuild rewrites only what changed.
game_data() { # <dest> [video]: the game files every platform reads, from the install copy
    mkdir -p "$1/main"
    rsync -a "$GAME/localization.txt" "$1/"
    rsync -a --delete --include='*.iwd' --exclude='*' "$GAME/main/" "$1/main/"
    if [ "${2:-}" = video ]; then rsync -a --delete "$GAME/main/video/" "$1/main/video/"; fi
    rsync -a --delete "$ZONES/zone/" "$1/zone/"
}

# The player's Black Ops II map extraction beside the repository's MapKit layouts: the layouts name their collision,
# links, mesh and images under imports/ (docs/BO2_MAPS.md).
# The weapons' mod.ff must be ffconv's 64-bit one (both packages run x86-64 builds); the scripts come from the
# repository's mods/bo2weapons.
# The native maps' colour maps (DIR/main/images/bo2_*.iwi) go in as one IWD, main/iw_bo2maps.iwd
# (tools/bo2/bo2_iwd.py), and the loose copies an older package holds are removed.
bo2_images() { # <dest>
    mkdir -p "$1/main"
    python3 "$ROOT/tools/bo2/bo2_iwd.py" "$BO2/main/images" "$1/main/iw_bo2maps.iwd" > /dev/null || return 1
    rm -f "$1"/main/images/bo2_*.iwi
    rmdir "$1/main/images" 2> /dev/null || true
}

# The BO2 weapons' images (DIR/mods/bo2weapons/images/*.iwi) go in as one IWD beside their mod.ff: a mod folder's
# IWDs load under any name (FS_AddGameDirectory); the loose copies an older package holds are removed.
bo2_weapons() { # <dest>
    mkdir -p "$1/mods/bo2weapons"
    rsync -a "$BO2/mods/bo2weapons/mod.ff" "$1/mods/bo2weapons/"
    python3 "$ROOT/tools/bo2/bo2_iwd.py" --pattern '*.iwi' "$BO2/mods/bo2weapons/images" \
        "$1/mods/bo2weapons/bo2weapons.iwd" > /dev/null || return 1
    rm -rf "$1/mods/bo2weapons/images"
}

bo2_data() { # <dest>
    [ -n "$BO2" ] || return 0
    if [ $BO2_MAPS = 1 ]; then
        rsync -a --include='bo2_*.json' --exclude='*' "$BO2/mods/mapkit/layouts/" "$1/mods/mapkit/layouts/"
        rsync -a "$BO2/mods/mapkit/imports/" "$1/mods/mapkit/imports/"
        # a map with a world of its own (tools/bo2/bo2_bsp.py): its zone, its BSP and its colour maps
        if [ -d "$BO2/usermaps" ] && ls "$BO2"/main/maps/*.d3dbsp > /dev/null 2>&1; then
            rsync -a "$BO2/usermaps/" "$1/usermaps/"
            rsync -a --include='*.d3dbsp' --exclude='*' "$BO2/main/maps/" "$1/main/maps/"
            bo2_images "$1"
        fi
    fi
    if [ $BO2_WEAPONS = 1 ]; then
        bo2_weapons "$1"
    fi
}

# The player's own build of the dual-wield weapons (mods/dualwield/README.md), on every platform: its scripts come
# from the repository's mods/dualwield, already copied.
dualwield_data() { # <dest>
    [ -n "$DUALWIELD" ] || return 0
    mkdir -p "$1/mods/dualwield"
    rsync -a "$DUALWIELD/mod.ff" "$1/mods/dualwield/"
    rsync -a --delete "$DUALWIELD/images/" "$1/mods/dualwield/images/"
}

# mods/unlimitedpap's Pack-a-Punch script is the retail one with the mod's changes, written from the player's own
# common_zombie_patch.ff (tools/unlimitedpap/make_perks.py) on every platform with game data. The copies of mods/ leave
# out a copy a developer generated in the tree, so a package without game data never carries one.
UPAP_SCRIPT=/unlimitedpap/maps/_zombiemode_perks.gsc
unlimitedpap_data() { # <dest>
    python3 "$ROOT/tools/unlimitedpap/make_perks.py" --game "$GAME" --out "$1/mods/unlimitedpap" > /dev/null
}

# The Switch's share of the player's Black Ops II extraction: the weapons (mod.ff and images, as on PC), and of the maps
# the native ones only (the start menu offers those, not the MapKit meshes): each <layout>_bsp.json with its zone, BSP
# and colour maps, and of its imports/<map>/ the node links, the blockers' props and their images, and the props
# collision a native layout's collision edit names (TranZit's), without the MapKit mesh and collision it does not use.
bo2_switch_data() { # <dest>
    [ -n "$BO2" ] || return 0
    # the weapons, for a join to a server that has them (the start menu loads them by default, "Armes BO2")
    if [ $BO2_WEAPONS = 1 ]; then
        bo2_weapons "$1"
    fi
    [ $BO2_MAPS = 1 ] || return 0
    [ -d "$BO2/usermaps" ] && ls "$BO2"/main/maps/*.d3dbsp > /dev/null 2>&1 || return 0
    mkdir -p "$1/mods/mapkit/layouts" "$1/mods/mapkit/imports" "$1/usermaps" "$1/main/maps"
    rsync -a --include='bo2_*_bsp.json' --exclude='*' "$BO2/mods/mapkit/layouts/" "$1/mods/mapkit/layouts/"
    local layout map
    for layout in "$BO2"/mods/mapkit/layouts/bo2_*_bsp.json; do
        map="$(basename "$layout" _bsp.json)"
        map="${map#bo2_}"
        [ -d "$BO2/mods/mapkit/imports/$map" ] || continue
        # a native map's props collision (TranZit's layout names it in its collision edit) comes too
        rsync -a --include='*.blockers.mesh.bin' --include='*.props.collision.bin' --exclude='*.mesh.bin' \
            --exclude='*.collision.bin' \
            "$BO2/mods/mapkit/imports/$map/" "$1/mods/mapkit/imports/$map/"
    done
    rsync -a "$BO2/usermaps/" "$1/usermaps/"
    rsync -a --include='*.d3dbsp' --exclude='*' "$BO2/main/maps/" "$1/main/maps/"
    bo2_images "$1"
}

# A package's main doc in English (README.txt) and its French copy (LISEZMOI.txt).
doc_file() { # <package dir> <en|fr>
    if [ "$2" = en ]; then echo "$1/README.txt"; else echo "$1/LISEZMOI.txt"; fi
}

# One of the two texts, by language (each may hold several lines).
say() { # <en|fr> <English> <French>
    if [ "$1" = en ]; then printf '%s\n' "$2"; else printf '%s\n' "$3"; fi
}

# The lines of a package's doc about the player's Black Ops II maps and weapons.
bo2_note() { # <en|fr>
    [ -n "$BO2" ] || return 0
    if [ "$BO2_MAPS" = 1 ]; then
        say "$1" \
"NUKETOWN    zmclient, Solo view: \"Mapkit: Nuketown (Black Ops II)\", from your own Black Ops II." \
"NUKETOWN    zmclient, vue Solo : « Mapkit : Nuketown (Black Ops II) », tirée de votre propre Black Ops II."
        if [ -f "$BO2/main/maps/zombie_bo2nuked.d3dbsp" ]; then
            say "$1" \
"            \"Mapkit: Nuketown native (Black Ops II, BSP world)\": the same, on its own BO1 world." \
"            « Mapkit : Nuketown native (Black Ops II, monde BSP) » : la même, sur son propre monde BO1."
        fi
        if [ -f "$BO2/mods/mapkit/layouts/bo2_zm_transit.json" ]; then
            say "$1" \
"TRANZIT     zmclient, Solo view: \"Mapkit: TranZit (Black Ops II)\", from your own Black Ops II." \
"TRANZIT     zmclient, vue Solo : « Mapkit : TranZit (Black Ops II) », de votre propre Black Ops II."
        fi
        if [ -f "$BO2/main/maps/zombie_bo2transit.d3dbsp" ]; then
            say "$1" \
"            \"Mapkit: TranZit native (Black Ops II, BSP world)\": the same, on its own BO1 world." \
"            « Mapkit : TranZit native (Black Ops II, monde BSP) » : la même, sur son propre monde BO1."
        fi
        if [ -f "$BO2/main/maps/zombie_bo2prison.d3dbsp" ]; then
            say "$1" \
"MOB OF THE  zmclient, Solo view: \"Mapkit: Mob of the Dead native (Black Ops II, BSP world)\", from your own
DEAD        Black Ops II: the island without the afterlife or the plane, the Pack-a-Punch in the cell block." \
"MOB OF THE  zmclient, vue Solo : « Mapkit : Mob of the Dead native (Black Ops II, monde BSP) », de votre
DEAD        propre Black Ops II : l'île sans l'après-vie ni l'avion, le Pack-a-Punch dans le bloc des
            cellules."
        fi
        if [ -f "$BO2/main/maps/zombie_bo2buried.d3dbsp" ]; then
            say "$1" \
"BURIED      zmclient, Solo view: \"Mapkit: Buried native (Black Ops II, BSP world)\", from your own
            Black Ops II: the town without Leroy or the haunted mansion." \
"BURIED      zmclient, vue Solo : « Mapkit : Buried native (Black Ops II, monde BSP) », de votre propre
            Black Ops II : la ville sans Leroy ni le manoir hanté."
        fi
    fi
    if [ "$BO2_WEAPONS" = 1 ]; then
        say "$1" \
"BO2 WEAPONS zmclient, Solo view: \"Black Ops II weapons\" (or zmadmin when it starts the server), from your
            own Black Ops II. A player who joins your server needs the same mod.ff." \
"ARMES BO2   zmclient, vue Solo : « Armes de Black Ops II » (ou zmadmin au lancement du serveur), tirées
            de votre propre Black Ops II. Un joueur qui rejoint votre serveur doit avoir le même mod.ff."
    fi
    echo
}

check_space() { # <dest dir>: each package is about the game data's size, and as much again when archived
    local per need avail have factor=2
    [ "$GAME_DATA" = 1 ] || return 0
    [ "$ARCHIVE" = none ] && factor=1
    per=$(du -sbc "$GAME"/main/*.iwd "$GAME/main/video" "$ZONES/zone" | tail -1 | cut -f1)
    need=$(( per * ${#PLATFORMS[@]} * factor ))
    # What an earlier run left is updated in place, not written again.
    have=$(du -sbc "$1"/BO1Zombies_* 2>/dev/null | tail -1 | cut -f1 || true)
    need=$(( need - ${have:-0} ))
    avail=$(df --output=avail -B1 "$1" | tail -1)
    if [ "$avail" -lt "$need" ]; then
        die "$(( need >> 30 )) GB may be needed in $1, $(( avail >> 30 )) GB free (try --out elsewhere or --archive none)"
    fi
}

# The last lines of a package's doc: what the folder holds of the game.
data_note() { # <en|fr>
    if [ "$GAME_DATA" = 1 ]; then
        say "$1" \
"This folder holds your own game files: keep it for your own machines, do not publish it." \
"Ce dossier contient vos propres fichiers de jeu : gardez-le pour vos machines, ne le publiez pas."
    else
        say "$1" \
"This folder holds no game file: before playing, start zmclient, Setup view (F7), which copies them
from your Call of Duty: Black Ops install (Steam), converts the zones and compiles the Vulkan shaders
(shaders.spv, with the package's glslang)." \
"Ce dossier ne contient aucun fichier du jeu : avant de jouer, lancez zmclient, vue Installation (F7),
qui les copie depuis votre installation de Call of Duty: Black Ops (Steam), convertit les zones et
compile les shaders Vulkan (shaders.spv, avec le glslang du paquet)."
    fi
}

# README.txt's and LISEZMOI.txt's closing lines: the Black Ops II note, then the game files note.
doc_notes() { # <package dir>
    local lang
    for lang in en fr; do
        { bo2_note "$lang"; data_note "$lang"; } >> "$(doc_file "$1" "$lang")"
    done
}

write_version() { # <dest> <platform> [extra line]
    {
        echo "BO1 Zombies port, $2 package"
        echo "sources: $VERSION"
        echo "packaged: $(date '+%Y-%m-%d %H:%M %z')"
        if [ -n "${3:-}" ]; then echo "$3"; fi
    } > "$1/VERSION.txt"
}

# Visual Studio's and System32's DLLs are read-only, and cp keeps that: the next run could not overwrite the copy.
copy_writable() { # <file> <dest dir>
    local to
    to="$2/$(basename "$1")"
    if [ -e "$to" ]; then chmod u+w "$to"; fi
    cp "$1" "$to"
    chmod u+w "$to"
}

copy_windows_runtimes() { # <dest>: what a Windows without Visual C++ or the DirectX runtime lacks, 64-bit
    local sys=/mnt/c/Windows/System32 crt f missing=()
    crt="$(ls -d /mnt/c/Program\ Files*/Microsoft\ Visual\ Studio/*/*/VC/Redist/MSVC/*/x64/Microsoft.VC14*.CRT 2>/dev/null | sort | tail -1 || true)"
    # WINDOWS_RUNTIMES: a folder holding the five DLLs, for a packaging without the Windows side (the CI's release job)
    if [ -n "${WINDOWS_RUNTIMES:-}" ]; then crt="$WINDOWS_RUNTIMES"; sys="$WINDOWS_RUNTIMES"; fi
    for f in msvcp140.dll vcruntime140.dll vcruntime140_1.dll; do
        if [ -n "$crt" ] && [ -f "$crt/$f" ]; then copy_writable "$crt/$f" "$1"
        elif [ -f "$sys/$f" ]; then copy_writable "$sys/$f" "$1"
        else missing+=("$f"); fi
    done
    for f in d3dx9_43.dll xinput1_3.dll; do
        if [ -f "$sys/$f" ]; then copy_writable "$sys/$f" "$1"; else missing+=("$f"); fi
    done
    [ ${#missing[@]} -eq 0 ] || echo "not found, the player needs the runtimes the README names: ${missing[*]}"
}

package_windows() {
    local d="$OUT/BO1Zombies_windows$SUFFIX"
    step "windows: $d"
    mkdir -p "$d/main"
    [ -f "$GLSLANG_WIN" ] || die "glslang.exe not found (build/glslang/windows/ or C:\\SDKs\\glslang-16.6.0\\bin)"
    cp "$ROOT/build/win64-msvc/Release/BO1Zombies.exe" "$ROOT/build/zmadmin/windows/zmadmin.exe" \
        "$ROOT/build/zmclient/windows/zmclient.exe" "$FFCONV_EXE" "$GLSLANG_WIN" "$d/"
    cp "$ROOT/third_party/glslang/LICENSE.txt" "$d/glslang-LICENSE.txt"
    copy_windows_runtimes "$d"
    mkdir -p "$d/switch-tools"
    cp "$UAM_EXE" "$ROOT/build/uam/windows/uam-LICENSE.txt" "$ROOT/tools/ffconv/gen/make_dksh_pack.py" \
        "$d/switch-tools/"
    rsync -a --delete --exclude "$UPAP_SCRIPT" "$ROOT/mods/" "$d/mods/"
    rsync -a "$ROOT/data/main/" "$d/main/"
    if [ "$GAME_DATA" = 1 ]; then
        game_data "$d" video; bo2_data "$d"; dualwield_data "$d"; unlimitedpap_data "$d"
        rsync -a "$WORK/spirv/shaders.spv" "$d/"
    fi
    cat > "$d/Play.bat" << 'EOF'
@echo off
rem Black Ops 1 Zombies, 64-bit. "Play.bat" opens the game's menu (Zombies, Solo, a map).
rem "Play.bat net <address[:port]> [name]" joins a dedicated server once the menu is up, and again whenever the game
rem is back at the menu. Example: Play.bat net 192.168.1.20:3074 Player2
rem Solo games show the zombie counter beside the Tab scoreboard (mods\zinfo); on a server, the server decides.
setlocal
set "HERE=%~dp0"
set "HERE=%HERE:~0,-1%"
set "NETARGS=+set net_ip 127.0.0.1 +set fs_mods zinfo"
if /i not "%~1"=="net" goto run
if "%~2"=="" (echo usage: Play.bat net ^<address[:port]^> [name] & pause & exit /b 1)
set "NETARGS=+set cl_autoConnect %~2"
if not "%~3"=="" set "NETARGS=%NETARGS% +set name %~3"
:run
cd /d "%HERE%"
start "" "%HERE%\BO1Zombies.exe" +set bo1_zombies 1 +set fs_b "%HERE%" +set fs_h "%HERE%" +set logfile 2 %NETARGS% +set r_fullscreen 0 +set r_borderless 1 +set vid_xpos 0 +set vid_ypos 0
exit /b 0
EOF
    cat > "$d/Server.bat" << 'EOF'
@echo off
rem Black Ops 1 Zombies dedicated server, listening on UDP on every interface. It opens its own console window.
rem   Server.bat [map] [port] [more + commands]      defaults: zombie_theater 3074
rem   Server.bat zombie_cosmodrome 3074 +set g_password secret
rem Settings: server\main\server.cfg; log: server\main\console_mp.log. Open the UDP port in the Windows firewall for
rem players on other machines: the server shows no firewall prompt.
setlocal
set "HERE=%~dp0"
set "HERE=%HERE:~0,-1%"
set "MAP=%~1"
if "%MAP%"=="" set "MAP=zombie_theater"
set "PORT=%~2"
if "%PORT%"=="" set "PORT=3074"
set "MORE="
shift
shift
:more
if "%~1"=="" goto run
set "MORE=%MORE% %1"
shift
goto more
:run
if not exist "%HERE%\server\main" mkdir "%HERE%\server\main"
start "" /D "%HERE%" "%HERE%\BO1Zombies.exe" +set fs_b "%HERE%" +set fs_h "%HERE%\server" +set bo1_server 1 +set net_ip 0.0.0.0 +set net_port %PORT%%MORE% +devmap %MAP%
exit /b 0
EOF
    sed -i 's/$/\r/' "$d/Play.bat" "$d/Server.bat"
    cat > "$d/README.txt" << 'EOF'
BO1 Zombies, 64-bit port for Windows: client and dedicated server
=================================================================

CLIENT      zmclient.exe       launcher: solo game (map, mods, horde, nightmare), join a server (favourites and
            local network servers), or start the local server and join it; config.cfg settings, free
            dvars, and installation of the game files from your Black Ops. ?: help in every view.
PLAY        Play.bat           opens the game's menu (Zombies, Solo, a map).
JOIN        Play.bat net 192.168.1.20:3074 MyName
            joins a dedicated server as soon as the menu is up, and goes back to it by itself after a drop.
SERVER      Server.bat [map] [port]          defaults: zombie_theater 3074
            Settings in server\main\server.cfg, log in server\main\console_mp.log.
            Open the UDP port in the Windows firewall for players on other machines.
TAB         while Tab is held, the zombies alive and those left in the round show on the left
            (zinfo mod, on by default in solo and on the server; "zinfo 0" in the console hides it).
ZOMBIES     /zm_where in the console: the position of each living zombie and its distance, nearest to
            farthest (a zombie you hear but cannot see); also in console_mp.log.
SPEEDRUN    at the bottom of the loading screen: the settings that change the game (mods, god mode, aim assist,
            start kit...) and a SHA-512 hash of the program and the loaded zones; "bo1_runinfo 2" also keeps it
            in a corner in game, 0 removes it (ZmClient: "Speedrun info"). The full hash is in
            console_mp.log (runinfo: lines), with the SHA-512 of the program alone (sha512sum's). It tells
            apart two runs made with different files; it proves nothing: a modified program can show
            any hash.
ADMIN       zmadmin.exe                      the server's admin console (players, game, settings,
            log). From this folder it also starts servers, several at once: one profile each
            (map, mods, port, rcon password, kept settings; F1, n to create one).
            zmadmin.exe --start <profile> starts it as saved, without questions (--detach: no interface).
            zmadmin.exe 192.168.1.20 -p <rcon_password> drives a remote server. ?: help in every view.
SWITCH      switch-tools\uam.exe             deko3d's shader compiler, to build on Windows a Switch
            package's shaders.dksh from your shaders.pack (Python 3 needed):
            python switch-tools\make_dksh_pack.py shaders.pack shaders.dksh --uam switch-tools\uam.exe
            Then copy shaders.dksh into switch\bo1zm\ on the SD card, beside shaders.pack.
VULKAN      ZmClient, Launch view (F4), "Graphics API": Vulkan instead of Direct3D 9 (or
            +set r_mod_gfxApi vulkan). It needs shaders.pack and shaders.spv beside BO1Zombies.exe; without them,
            or without a Vulkan driver, the game goes back to Direct3D 9 and says so in main\console_mp.log
            (r_mod_gfxApi: lines). ZmClient, Setup view (F7), makes them again from your game: ffconv
            writes shaders.pack with the zones, glslang.exe compiles it into shaders.spv (licence:
            glslang-LICENSE.txt). vk_pipelines.bin, written by the game, is your graphics card's cache: it is safe
            to delete.
WINE        if the game crashes or stays on a black screen at start under wine (wine's xaudio2 sound), write
            nosnd in a launch.cfg file beside BO1Zombies.exe: the game then starts without sound.

A launch.cfg file beside BO1Zombies.exe is added to the command line, for example:
    +set cl_autoConnect 192.168.1.20:3074
    +set cl_allowWanConnect 1        (for a server outside the local network)

REQUIRES    Windows 10 or 11, 64-bit. Nothing else to install: the folder already holds the Visual C++ runtime
            (msvcp140, vcruntime140, vcruntime140_1) and the two DirectX DLLs a fresh Windows lacks
            (d3dx9_43, xinput1_3); Windows provides the rest (Direct3D 9, DirectSound, network).
            - The graphics card's driver (NVIDIA, AMD or Intel) must be installed: with the "Microsoft Basic
              Display Adapter", Direct3D 9 runs in software and the game crawls.
            - The .exe files are not signed: if SmartScreen shows "Windows protected your PC",
              click "More info", then "Run anyway".
            - If the game does not start for want of a DLL, install Microsoft's "Visual C++ Redistributable
              2015-2022 (x64)" and "DirectX End-User Runtime" (June 2010).

EOF
    cat > "$d/LISEZMOI.txt" << 'EOF'
BO1 Zombies, portage 64 bits pour Windows : client et serveur dédié
===================================================================

CLIENT      zmclient.exe       lanceur : partie solo (map, mods, horde, nightmare), rejoindre un serveur (favoris et
            serveurs du réseau local), ou lancer le serveur local et le rejoindre ; réglages de config.cfg,
            dvars libres, et installation des fichiers du jeu depuis votre Black Ops. ? : aide dans chaque vue.
JOUER       Play.bat           ouvre le menu du jeu (Zombies, Solo, une map).
REJOINDRE   Play.bat net 192.168.1.20:3074 MonNom
            rejoint un serveur dédié dès que le menu est prêt, et y revient tout seul après une coupure.
SERVEUR     Server.bat [map] [port]          par défaut : zombie_theater 3074
            Réglages dans server\main\server.cfg, journal dans server\main\console_mp.log.
            Ouvrez le port UDP dans le pare-feu de Windows pour les joueurs d'autres machines.
TAB         en tenant Tab, les zombies en vie et ceux qui restent dans la manche s'affichent à gauche
            (mod zinfo, actif par défaut en solo et sur le serveur ; « zinfo 0 » dans la console le cache).
ZOMBIES     /zm_where dans la console : la position de chaque zombie vivant et sa distance, du plus proche au
            plus loin (un zombie qu'on entend sans le voir) ; aussi dans console_mp.log.
SPEEDRUN    en bas de l'écran de chargement : les réglages qui changent la partie (mods, god mode, aim assist, kit
            de départ...) et un hash SHA-512 du programme et des zones chargées ; « bo1_runinfo 2 » le garde aussi
            dans un coin en jeu, 0 l'enlève (ZmClient : « Infos speedrun »). Le hash complet est dans
            console_mp.log (lignes runinfo:), avec le SHA-512 du programme seul (celui de sha512sum). Il distingue
            deux runs faites avec des fichiers différents ; il ne prouve rien : un programme modifié peut afficher
            n'importe quel hash.
ADMIN       zmadmin.exe                      console d'administration du serveur (joueurs, partie, réglages,
            log). Depuis ce dossier, elle lance aussi des serveurs, plusieurs à la fois : un profil chacun
            (map, mods, port, mot de passe rcon, réglages gardés ; F1, n pour en créer un).
            zmadmin.exe --start <profil> le lance tel qu'enregistré, sans question (--detach : sans interface).
            zmadmin.exe 192.168.1.20 -p <rcon_password> pilote un serveur distant. ? : aide dans chaque vue.
SWITCH      switch-tools\uam.exe             le compilateur de shaders de deko3d, pour faire sous Windows le
            shaders.dksh d'un paquet Switch à partir de votre shaders.pack (Python 3 nécessaire) :
            python switch-tools\make_dksh_pack.py shaders.pack shaders.dksh --uam switch-tools\uam.exe
            Copiez ensuite shaders.dksh dans switch\bo1zm\ sur la carte SD, à côté de shaders.pack.
VULKAN      ZmClient, vue Lancement (F4), « API graphique » : Vulkan au lieu de Direct3D 9 (ou
            +set r_mod_gfxApi vulkan). Il faut shaders.pack et shaders.spv à côté de BO1Zombies.exe ; sans eux, ou
            sans pilote Vulkan, le jeu reprend Direct3D 9 et l'écrit dans main\console_mp.log (lignes
            r_mod_gfxApi:). ZmClient, vue Installation (F7), les refait depuis votre jeu : ffconv écrit
            shaders.pack avec les zones, glslang.exe le compile en shaders.spv (licence : glslang-LICENSE.txt).
            vk_pipelines.bin, écrit par le jeu, est le cache de votre carte graphique : il se supprime sans risque.
WINE        si le jeu plante ou reste sur un écran noir au démarrage sous wine (son xaudio2 de wine), écrivez
            nosnd dans un fichier launch.cfg à côté de BO1Zombies.exe : le jeu démarre alors sans son.

Un fichier launch.cfg posé à côté de BO1Zombies.exe est ajouté à la ligne de commande, par exemple :
    +set cl_autoConnect 192.168.1.20:3074
    +set cl_allowWanConnect 1        (pour un serveur hors du réseau local)

PRÉREQUIS   Windows 10 ou 11 en 64 bits. Rien d'autre à installer : le dossier contient déjà le runtime Visual C++
            (msvcp140, vcruntime140, vcruntime140_1) et les deux DLL de DirectX absentes d'un Windows neuf
            (d3dx9_43, xinput1_3) ; Windows fournit le reste (Direct3D 9, DirectSound, réseau).
            - Le pilote de la carte graphique (NVIDIA, AMD ou Intel) doit être installé : avec la « Carte vidéo
              de base Microsoft », Direct3D 9 tourne en logiciel et le jeu rame.
            - Les .exe ne sont pas signés : si SmartScreen affiche « Windows a protégé votre ordinateur »,
              cliquez sur « Informations complémentaires » puis « Exécuter quand même ».
            - Si le jeu ne démarre pas faute de DLL, installez le « Visual C++ Redistributable 2015-2022 (x64) »
              et le « DirectX End-User Runtime » (juin 2010) de Microsoft.

EOF
    doc_notes "$d"
    write_version "$d" windows "zmadmin: $ZMADMIN_VERSION, zmclient: $ZMCLIENT_VERSION"
}

package_linux() {
    local d="$OUT/BO1Zombies_linux$SUFFIX"
    step "linux: $d"
    mkdir -p "$d/main"
    cp "$WORK/linux/Release/BO1Zombies" "$ROOT/build/zmadmin/linux/zmadmin" "$ROOT/build/zmclient/linux/zmclient" \
        "$FFCONV_EXE" "$d/"
    if [ -f "$GLSLANG_LINUX" ]; then
        cp "$GLSLANG_LINUX" "$d/glslang"
        chmod +x "$d/glslang"
        cp "$ROOT/third_party/glslang/LICENSE.txt" "$d/glslang-LICENSE.txt"
    else
        rm -f "$d/glslang" "$d/glslang-LICENSE.txt"
        echo "no build/glslang/linux/glslang (tools/ci/install_glslang.sh): the package relies on the system's glslang"
    fi
    rsync -a --delete --exclude "$UPAP_SCRIPT" "$ROOT/mods/" "$d/mods/"
    rsync -a "$ROOT/data/main/" "$d/main/"
    if [ "$GAME_DATA" = 1 ]; then
        game_data "$d" video
        bo2_data "$d"
        dualwield_data "$d"
        unlimitedpap_data "$d"
        cp "$ZONES/shaders.pack" "$d/"
        rsync -a "$WORK/spirv/shaders.spv" "$d/"
    fi
    cat > "$d/play.sh" << 'EOF'
#!/bin/bash
# Black Ops 1 Zombies, Linux client (OpenGL 4.3). ./play.sh opens the game's menu (Zombies, Solo, a map).
#   ./play.sh net <address[:port]> [name]   joins a dedicated server once the menu is up, and again whenever the game
#                                           is back at the menu
#   FULLSCREEN=1 ./play.sh                  full screen instead of a 1280x720 window
# Solo games show the zombie counter beside the Tab scoreboard (mods/zinfo); on a server, the server decides.
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
ARGS=(+set bo1_zombies 1 +set fs_b "$HERE" +set fs_h "$HERE" +set logfile 2)
if [ "${1:-}" = net ]; then
    [ -n "${2:-}" ] || { echo "usage: $0 net <address[:port]> [name]" >&2; exit 1; }
    ARGS+=(+set cl_autoConnect "$2")
    if [ -n "${3:-}" ]; then ARGS+=(+set name "$3"); fi
else
    ARGS+=(+set net_ip 127.0.0.1 +set fs_mods zinfo)
fi
if [ "${FULLSCREEN:-0}" = 1 ]; then
    ARGS+=(+set r_fullscreen 1 +set r_borderless 0)
else
    ARGS+=(+set r_fullscreen 0 +set r_borderless 1 +set r_customMode 1280x720 +set vid_xpos 60 +set vid_ypos 60)
fi
cd "$HERE"
exec ./BO1Zombies "${ARGS[@]}"
EOF
    cat > "$d/server.sh" << 'EOF'
#!/bin/bash
# Black Ops 1 Zombies dedicated server, listening on UDP on every interface. In a terminal it shows the curses
# console; started by a service or with its output redirected it keeps the plain console (stdout / stdin).
#   ./server.sh [map] [port] [more + commands]      defaults: zombie_theater 3074
#   ./server.sh zombie_cosmodrome 3074 +set g_password secret
# Settings: server/main/server.cfg; log: server/main/console_mp.log.
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
MAP="${1:-zombie_theater}"
PORT="${2:-3074}"
shift $(( $# < 2 ? $# : 2 ))
mkdir -p "$HERE/server/main"
cd "$HERE"
exec ./BO1Zombies +set fs_b "$HERE" +set fs_h "$HERE/server" +set bo1_server 1 +set net_ip 0.0.0.0 +set net_port "$PORT" "$@" +devmap "$MAP"
EOF
    chmod +x "$d/BO1Zombies" "$d/zmadmin" "$d/zmclient" "$d/play.sh" "$d/server.sh"
    cat > "$d/README.txt" << 'EOF'
BO1 Zombies, Linux x86-64 port: client (OpenGL 4.3) and dedicated server
========================================================================

CLIENT      ./zmclient                    launcher: solo game (map, mods, horde, nightmare), join a server
            (favourites and local network), or start the local server and join it; config.cfg, free dvars,
            installation of the game files (the zone conversion runs ffconv.exe under wine).
PLAY        ./play.sh                     opens the game's menu (Zombies, Solo, a map).
            FULLSCREEN=1 ./play.sh        full screen.
VULKAN      optional, OpenGL stays the default renderer: zmclient, Launch view, "Graphics API" Vulkan,
            then "Upscaling" (FSR 1.0, Arm ASR, supersampling); or BO1_GFX_BACKEND=vulkan ./play.sh.
            It needs shaders.spv beside the program and a Vulkan 1.3 driver. Without one the game does not
            start: go back to OpenGL.
JOIN        ./play.sh net 192.168.1.20:3074 MyName
            joins a dedicated server as soon as the menu is up, and goes back to it by itself after a drop.
SERVER      ./server.sh [map] [port]      defaults: zombie_theater 3074
            In a terminal it shows its curses console. Settings in server/main/server.cfg, log in
            server/main/console_mp.log.
TAB         while Tab is held, the zombies alive and those left in the round show on the left
            (zinfo mod, on by default in solo and on the server; "zinfo 0" in the console hides it).
ZOMBIES     /zm_where in the console: the position of each living zombie and its distance, nearest to
            farthest (a zombie you hear but cannot see); also in console_mp.log.
SPEEDRUN    at the bottom of the loading screen: the settings that change the game (mods, god mode, aim assist,
            start kit...) and a SHA-512 hash of the program and the loaded zones; "bo1_runinfo 2" also keeps it
            in a corner in game, 0 removes it (ZmClient: "Speedrun info"). The full hash is in
            console_mp.log (runinfo: lines), with the SHA-512 of the program alone (sha512sum's). It tells
            apart two runs made with different files; it proves nothing: a modified program can show
            any hash.
ADMIN       ./zmadmin                     the server's admin console (players, game, settings, log).
            From this folder it also starts servers, several at once: one profile each (map, mods,
            port, rcon password, kept settings; F1, n to create one).
            ./zmadmin --start <profile> starts it as saved, without questions (--detach: no interface).
            ./zmadmin 192.168.1.20 -p <rcon_password> drives a remote server. ?: help in every view.

Requires: SDL2 and ncurses (Debian, Ubuntu: sudo apt install libsdl2-2.0-0 libncurses6) and an OpenGL 4.3 driver.
Keep this folder on a Linux file system (ext4): from /mnt/c under WSL, a map takes minutes to load.
The client has no sound or controller yet.

EOF
    cat > "$d/LISEZMOI.txt" << 'EOF'
BO1 Zombies, portage Linux x86-64 : client (OpenGL 4.3) et serveur dédié
========================================================================

CLIENT      ./zmclient                    lanceur : partie solo (map, mods, horde, nightmare), rejoindre un serveur
            (favoris et réseau local), ou lancer le serveur local et le rejoindre ; config.cfg, dvars libres,
            installation des fichiers du jeu (la conversion des zones lance ffconv.exe avec wine).
JOUER       ./play.sh                     ouvre le menu du jeu (Zombies, Solo, une map).
            FULLSCREEN=1 ./play.sh        en plein écran.
VULKAN      facultatif, OpenGL reste le rendu par défaut : zmclient, vue Lancement, « API graphique » Vulkan,
            puis « Agrandissement » (FSR 1.0, Arm ASR, suréchantillonnage) ; ou BO1_GFX_BACKEND=vulkan ./play.sh.
            Il faut shaders.spv à côté du programme et un pilote Vulkan 1.3. Sans lui le jeu ne démarre pas :
            repassez à OpenGL.
REJOINDRE   ./play.sh net 192.168.1.20:3074 MonNom
            rejoint un serveur dédié dès que le menu est prêt, et y revient tout seul après une coupure.
SERVEUR     ./server.sh [map] [port]      par défaut : zombie_theater 3074
            Dans un terminal, il affiche sa console curses. Réglages dans server/main/server.cfg, journal dans
            server/main/console_mp.log.
TAB         en tenant Tab, les zombies en vie et ceux qui restent dans la manche s'affichent à gauche
            (mod zinfo, actif par défaut en solo et sur le serveur ; « zinfo 0 » dans la console le cache).
ZOMBIES     /zm_where dans la console : la position de chaque zombie vivant et sa distance, du plus proche au
            plus loin (un zombie qu'on entend sans le voir) ; aussi dans console_mp.log.
SPEEDRUN    en bas de l'écran de chargement : les réglages qui changent la partie (mods, god mode, aim assist, kit
            de départ...) et un hash SHA-512 du programme et des zones chargées ; « bo1_runinfo 2 » le garde aussi
            dans un coin en jeu, 0 l'enlève (ZmClient : « Infos speedrun »). Le hash complet est dans
            console_mp.log (lignes runinfo:), avec le SHA-512 du programme seul (celui de sha512sum). Il distingue
            deux runs faites avec des fichiers différents ; il ne prouve rien : un programme modifié peut afficher
            n'importe quel hash.
ADMIN       ./zmadmin                     console d'administration du serveur (joueurs, partie, réglages, log).
            Depuis ce dossier, elle lance aussi des serveurs, plusieurs à la fois : un profil chacun (map, mods,
            port, mot de passe rcon, réglages gardés ; F1, n pour en créer un).
            ./zmadmin --start <profil> le lance tel qu'enregistré, sans question (--detach : sans interface).
            ./zmadmin 192.168.1.20 -p <rcon_password> pilote un serveur distant. ? : aide dans chaque vue.

Prérequis : SDL2 et ncurses (Debian, Ubuntu : sudo apt install libsdl2-2.0-0 libncurses6) et un pilote OpenGL 4.3.
Gardez ce dossier sur un système de fichiers Linux (ext4) : depuis /mnt/c sous WSL, une map met des minutes à charger.
Le client n'a pas encore de son ni de manette.

EOF
    doc_notes "$d"
    write_version "$d" linux "zmadmin: $ZMADMIN_VERSION, zmclient: $ZMCLIENT_VERSION"
}

package_switch() {
    local d="$OUT/BO1Zombies_switch$SUFFIX" sd
    sd="$d/switch/bo1zm"
    step "switch: $d"
    mkdir -p "$sd"
    cp "$SWDIR/Release/BO1Zombies.nro" "$sd/"
    # The start menu stacks mods/zinfo (Tab counter) and mods/admin (start points and perks): the engine reads mods
    # under its base folder, sdmc:/switch/bo1zm/mods (FS_Startup)
    rsync -a --delete --exclude "$UPAP_SCRIPT" "$ROOT/mods/" "$sd/mods/"
    # main/playlists_sp.info sets scr_zm_extra_perk_* (bg_misc.cpp, BG_SetZombieExternalDvars): without it retail
    # _zombiemode_ffotd removes Mule Kick, and on a MapKit empty base _zombiemode_perks::init then finds no machine and
    # returns before it sets packapunch_timeout (the Pack-a-Punch kept the weapon) and the Juggernog health
    mkdir -p "$sd/main"
    rsync -a "$ROOT/data/main/" "$sd/main/"
    if [ "$GAME_DATA" = 0 ]; then
        # The tools that complete it from the player's own Black Ops (tools/switch_setup): ffconv for the zones and
        # shaders.pack, uam and make_dksh_pack for shaders.dksh, built from the same sources as this .nro.
        mkdir -p "$d/tools/windows" "$d/tools/linux"
        cp "$ROOT/tools/switch_setup/setup_switch.ps1" "$ROOT/tools/switch_setup/Setup-Switch.bat" \
            "$ROOT/tools/switch_setup/setup_switch.sh" "$d/"
        sed -i 's/\r*$/\r/' "$d/Setup-Switch.bat"
        chmod +x "$d/setup_switch.sh"
        cp "$FFCONV_EXE" "$UAM_EXE" "$DKSH_TOOL_EXE" "$d/tools/windows/"
        cp "$UAM_LINUX" "$ROOT/tools/ffconv/gen/make_dksh_pack.py" "$d/tools/linux/"
        cp "$ROOT/build/uam/windows/uam-LICENSE.txt" "$d/tools/"
        chmod +x "$d/tools/linux/uam"
        cat > "$d/README.txt" << 'EOF'
BO1 Zombies, Nintendo Switch port (homebrew, Atmosphere): to complete with your game
====================================================================================

This folder holds no game file: BO1Zombies.nro, the mods (scripts) and the tools that add, from
YOUR Call of Duty: Black Ops (PC, Steam), what it needs in switch/bo1zm/:
  localization.txt and main/*.iwd (copied), zone/ and shaders.pack (zones converted to 64-bit by ffconv),
  shaders.dksh (shaders.pack compiled by uam, deko3d's shader compiler).
Your install is only read. Allow about 8 GB of disk and 10 to 15 minutes.

BROWSER     https://thaolia.github.io/bo1-zombies-enhanced-edition/ does the same with nothing to install
            (your game stays on your PC): Chrome or Edge write switch/bo1zm/ straight to the SD card,
            any browser can save it as a ZIP. The scripts below are the alternative.
WINDOWS     double-click Setup-Switch.bat (Steam install in its default folder), or from a command
            line: Setup-Switch.bat "D:\Games\Call of Duty Black Ops"  (the folder of BlackOps.exe).
LINUX       ./setup_switch.sh "/path/to/Call of Duty Black Ops"
            ffconv is a Windows program: it runs through wine (wine and winepath), or directly under
            WSL. shaders.dksh needs python3.
LOG         setup_switch.log, beside the script.

Then copy this directory's "switch" folder to the ROOT of the SD card (it merges with /switch):
/switch/bo1zm/BO1Zombies.nro, with zone/, main/, mods/, shaders.pack, shaders.dksh and localization.txt.
BO1Zombies.nro, shaders.pack and shaders.dksh go together: after a new version, run the script again.

STARTING (application mode required)
  From the HOME menu, HOLD R while starting an installed game: the Homebrew Menu opens with all the memory.
  Choose "BO1 Zombies".

GAME LOG
  /switch/bo1zm/boot.log: send it back if something goes wrong.

Once completed, this folder holds your own game files: keep it for your own devices, do not publish it.
EOF
        cat > "$d/LISEZMOI.txt" << 'EOF'
BO1 Zombies, portage Nintendo Switch (homebrew, Atmosphère) : à compléter avec votre jeu
=======================================================================================

Ce dossier ne contient aucun fichier du jeu : BO1Zombies.nro, les mods (scripts) et les outils qui ajoutent, depuis
VOTRE Call of Duty: Black Ops (PC, Steam), ce qu'il lui faut dans switch/bo1zm/ :
  localization.txt et main/*.iwd (copiés), zone/ et shaders.pack (zones converties en 64 bits par ffconv),
  shaders.dksh (shaders.pack compilé par uam, le compilateur de shaders de deko3d).
Votre installation n'est que lue. Comptez environ 8 Go sur le disque et 10 à 15 minutes.

NAVIGATEUR  https://thaolia.github.io/bo1-zombies-enhanced-edition/ fait la même chose sans rien installer (votre
            jeu reste sur votre PC) : Chrome ou Edge écrivent switch/bo1zm/ directement sur la carte SD, tout
            navigateur peut l'enregistrer en ZIP. Les scripts ci-dessous sont l'autre solution.
WINDOWS     double-cliquez Setup-Switch.bat (installation Steam à son emplacement par défaut), ou en ligne de
            commande : Setup-Switch.bat "D:\Jeux\Call of Duty Black Ops"  (le dossier de BlackOps.exe).
LINUX       ./setup_switch.sh "/chemin/vers/Call of Duty Black Ops"
            ffconv est un programme Windows : il passe par wine (wine et winepath), ou tourne directement sous
            WSL. shaders.dksh demande python3.
JOURNAL     setup_switch.log, à côté du script.

Ensuite, copiez le dossier « switch » de ce répertoire à la RACINE de la carte SD (il se fusionne avec /switch) :
/switch/bo1zm/BO1Zombies.nro, avec zone/, main/, mods/, shaders.pack, shaders.dksh et localization.txt.
BO1Zombies.nro, shaders.pack et shaders.dksh vont ensemble : après une nouvelle version, relancez le script.

LANCEMENT (mode application obligatoire)
  Depuis l'accueil, MAINTENEZ R en lançant un jeu installé : le Homebrew Menu s'ouvre avec toute la mémoire.
  Choisissez « BO1 Zombies ».

JOURNAL DU JEU
  /switch/bo1zm/boot.log : à renvoyer en cas de problème.

Une fois complété, ce dossier contient vos propres fichiers de jeu : gardez-le pour vos appareils, ne le publiez pas.
EOF
        write_version "$d" switch "nro build: $(cat "$SWDIR/romfs/build.txt"), PGO profile: $(cat "$SWDIR/pgo.profile" 2>/dev/null || echo none)"
        return
    fi
    game_data "$sd"
    if [ "$GAME_DATA" = 1 ]; then bo2_switch_data "$sd"; dualwield_data "$sd"; unlimitedpap_data "$sd"; fi
    cp "$ZONES/shaders.pack" "$WORK/dksh/shaders.dksh" "$sd/"
    # Bring-up switches (no menu, debug dumps, applet mode) never belong in a package.
    rm -f "$sd/skip_menu" "$sd/deko3d_debug" "$sd/allow_applet"
    cat > "$d/README.txt" << 'EOF'
BO1 Zombies, Nintendo Switch port (homebrew, Atmosphere)
========================================================

INSTALLATION
  Copy this directory's "switch" folder to the ROOT of the SD card (it merges with /switch):
  /switch/bo1zm/BO1Zombies.nro, with zone/, main/, mods/, shaders.pack, shaders.dksh and localization.txt.
  BO1Zombies.nro, shaders.pack and shaders.dksh go together: always replace all three.

STARTING (application mode required)
  From the HOME menu, HOLD R while starting an installed game: the Homebrew Menu opens with all the memory.
  Choose "BO1 Zombies".

START MENU
  Map, aim assist, god mode, zombie counter, renderer, FPS limit, shadows, texture filter, controllers.
  "Resolution": 720p, or 540p / 480p for more FPS; online, 540p holds 30 FPS better than 720p.
  "Button mapping": the Switch button of each game action (fire, aim, jump...), as you like.
  "Start kit": the points (up to 100,000) and perks given on arrival on the map in solo; a perk
  is given only if the map has its machine.
  + starts the game. The zombie counter (on by default) shows the zombies alive and those left
  in the round beside the scoreboard; on a server, the server decides.
  "Nuketown (BO2, native)" shows in the map list when this package holds your own extraction of
  Black Ops II (make_dist.sh --bo2): the native Nuketown, on its own BO1 world.
  "Server" opens the connection screen: turn it on, enter the IP address and port of the PC running the
  server (Server.bat or server.sh, port 3074 by default) and your name. The console must be on Wi-Fi.
  Local network servers show there by themselves ("Auto search") or with "Search now":
  A on one of them fills in its address and port. "BO2 weapons" (Yes by default) loads your Black Ops II
  weapons to join a server that has them; without them, the game crashes on such a server.
  "Dual wield" (Start kit screen in solo, Server screen to join): when this package holds your own
  mods/dualwield (make_dist.sh --dualwield), Pack-a-Punch dual-wields the Ray Gun and the Thundergun (and the
  PPSh, if this mod was made with the "Relaxing Dual Wield" archive).
  Start kit screen, also: "Hit marker" (an X on each zombie hit), "Unlimited Pack-a-Punch" (price and
  damage doubled on each pass; its script is written from your zones into mods/unlimitedpap), "Zombie spawn
  rate" (2 to 10 times faster, short breaks between rounds) and "Sprint to barriers".
  "Speedrun info": the game's settings and a SHA-512 hash of the program and the loaded zones, at the bottom
  of the loading screen (by default), or also in a corner in game; the full hash is in boot.log (runinfo:).

LOG
  /switch/bo1zm/boot.log: send it back if something goes wrong.

This folder holds your own game files: keep it for your own devices, do not publish it.
EOF
    cat > "$d/LISEZMOI.txt" << 'EOF'
BO1 Zombies, portage Nintendo Switch (homebrew, Atmosphère)
===========================================================

INSTALLATION
  Copiez le dossier « switch » de ce répertoire à la RACINE de la carte SD (il se fusionne avec /switch) :
  /switch/bo1zm/BO1Zombies.nro, avec zone/, main/, mods/, shaders.pack, shaders.dksh et localization.txt.
  BO1Zombies.nro, shaders.pack et shaders.dksh vont ensemble : remplacez-les toujours tous les trois.

LANCEMENT (mode application obligatoire)
  Depuis l'accueil, MAINTENEZ R en lançant un jeu installé : le Homebrew Menu s'ouvre avec toute la mémoire.
  Choisissez « BO1 Zombies ».

MENU DE DÉPART
  Map, aim assist, god mode, compteur de zombies, rendu, limite de FPS, ombres, filtre de texture, manettes.
  « Resolution » : 720p, ou 540p / 480p pour plus de FPS ; en ligne, 540p tient mieux les 30 FPS que 720p.
  « Touches manette » : le bouton de la Switch de chaque action du jeu (tirer, viser, sauter...), au choix.
  « Départ » : les points (jusqu'à 100 000) et les atouts donnés à l'arrivée sur la map en solo ; un atout
  n'est donné que si la map a sa machine.
  + lance la partie. Le compteur de zombies (activé par défaut) affiche les zombies en vie et ceux qui restent
  dans la manche à côté du tableau des scores ; sur un serveur, c'est le serveur qui le décide.
  « Nuketown (BO2, natif) » apparaît dans la liste des maps quand ce paquet contient votre propre extraction de
  Black Ops II (make_dist.sh --bo2) : la Nuketown native, sur son propre monde BO1.
  « Serveur » ouvre l'écran de connexion : activez-la, entrez l'adresse IP et le port du PC qui fait tourner le
  serveur (Server.bat ou server.sh, port 3074 par défaut) et votre nom. La console doit être en Wi-Fi.
  Les serveurs du réseau local s'y affichent tout seuls (« Recherche auto ») ou avec « Chercher maintenant » :
  A sur l'un d'eux remplit son adresse et son port. « Armes BO2 » (Oui par défaut) charge vos armes Black Ops II pour
  rejoindre un serveur qui les a ; sans elles, le jeu plante sur un tel serveur.
  « Armes doublées » (écran Départ en solo, écran Serveur pour rejoindre) : quand ce paquet contient votre propre
  mods/dualwield (make_dist.sh --dualwield), le Pack-a-Punch double le Ray Gun et le Thundergun (et le PPSh,
  si ce mod a été fait avec l'archive « Relaxing Dual Wield »).
  Écran Départ, aussi : « Hit marker » (un X à chaque zombie touché), « Pack-a-Punch illimité » (prix et dégâts
  doublés à chaque passage ; son script est écrit depuis vos zones dans mods/unlimitedpap), « Apparition zombies »
  (de 2 à 10 fois plus vite, pauses courtes entre les manches) et « Sprint aux barricades ».
  « Infos speedrun » : les réglages de la partie et un hash SHA-512 du programme et des zones chargées, en bas de
  l'écran de chargement (par défaut), ou aussi dans un coin en jeu ; le hash complet est dans boot.log (runinfo:).

JOURNAL
  /switch/bo1zm/boot.log : à renvoyer en cas de problème.

Ce dossier contient vos propres fichiers de jeu : gardez-le pour vos appareils, ne le publiez pas.
EOF
    write_version "$d" switch "nro build: $(cat "$SWDIR/romfs/build.txt"), PGO profile: $(cat "$SWDIR/pgo.profile" 2>/dev/null || echo none)"
}

package_openbsd() {
    local d="$OUT/BO1Zombies_openbsd$SUFFIX" f
    step "openbsd: $d"
    mkdir -p "$d/main"
    for f in "${OPENBSD_FLAVORS[@]}"; do cp "$WORK/openbsd-$f/Release/BO1Zombies" "$d/BO1Zombies-$f"; done
    cp "$ROOT/build/zmadmin/openbsd/zmadmin" "$ROOT/build/zmclient/openbsd/zmclient" "$d/"
    rsync -a --delete --exclude "$UPAP_SCRIPT" "$ROOT/mods/" "$d/mods/"
    rsync -a "$ROOT/data/main/" "$d/main/"
    if [ "$GAME_DATA" = 1 ]; then
        game_data "$d" video
        bo2_data "$d"
        dualwield_data "$d"
        unlimitedpap_data "$d"
        cp "$ZONES/shaders.pack" "$d/"
        rsync -a "$WORK/spirv/shaders.spv" "$d/"
    fi
    # OpenBSD's base system has no bash: both scripts are POSIX sh (ksh).
    cat > "$d/bo1_program.sh" << 'EOF'
# Sourced by play.sh and server.sh: the program built for the running OpenBSD, and the data size limit raised.
# -current and the release do not share an ABI: a snapshot's kern.version says -current or -beta.
# BO1_OPENBSD=8.0 or BO1_OPENBSD=current forces one.
bo1_program() { # <data size the program wants, in KB>
    flavor="${BO1_OPENBSD:-}"
    if [ -z "$flavor" ]; then
        case "$(sysctl -n kern.version 2>/dev/null | head -n 1)" in
        *-current* | *-beta*) flavor=current ;;
        *) flavor="$(uname -r)" ;;
        esac
    fi
    if [ ! -x "$HERE/BO1Zombies-$flavor" ]; then
        echo "no program for OpenBSD $flavor here: BO1Zombies-8.0 (the release) or BO1Zombies-current;" >&2
        echo "set BO1_OPENBSD=8.0 or BO1_OPENBSD=current to pick one" >&2
        exit 1
    fi
    PROGRAM="$HERE/BO1Zombies-$flavor"
    # OpenBSD counts mmap against the data size limit (login.conf's datasize): raise it to the class's maximum.
    ulimit -d "$(ulimit -H -d)" 2>/dev/null || true
    case "$(ulimit -d)" in
    unlimited) ;;
    *) [ "$(ulimit -d)" -ge "$1" ] ||
        echo "warning: data size limit $(ulimit -d) KB, under the $1 KB a map may need (datasize in /etc/login.conf)" >&2 ;;
    esac
}
EOF
    cat > "$d/play.sh" << 'EOF'
#!/bin/sh
# Black Ops 1 Zombies, OpenBSD client (OpenGL 4.3). ./play.sh opens the game's menu (Zombies, Solo, a map).
#   ./play.sh net <address[:port]> [name]   joins a dedicated server once the menu is up, and again whenever the game
#                                           is back at the menu
#   FULLSCREEN=1 ./play.sh                  full screen instead of a 1280x720 window
# Solo games show the zombie counter beside the Tab scoreboard (mods/zinfo); on a server, the server decides.
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
. "$HERE/bo1_program.sh"
bo1_program 3145728
NET=""
if [ "${1:-}" = net ]; then
    [ -n "${2:-}" ] || { echo "usage: $0 net <address[:port]> [name]" >&2; exit 1; }
    NET="$2"
fi
NAME="${3:-}"
if [ "${FULLSCREEN:-0}" = 1 ]; then
    set -- +set r_fullscreen 1 +set r_borderless 0
else
    set -- +set r_fullscreen 0 +set r_borderless 1 +set r_customMode 1280x720 +set vid_xpos 60 +set vid_ypos 60
fi
if [ -n "$NET" ]; then
    set -- "$@" +set cl_autoConnect "$NET"
    if [ -n "$NAME" ]; then set -- "$@" +set name "$NAME"; fi
else
    set -- "$@" +set net_ip 127.0.0.1 +set fs_mods zinfo
fi
cd "$HERE"
exec "$PROGRAM" +set bo1_zombies 1 +set fs_b "$HERE" +set fs_h "$HERE" +set logfile 2 "$@"
EOF
    cat > "$d/server.sh" << 'EOF'
#!/bin/sh
# Black Ops 1 Zombies dedicated server, listening on UDP on every interface. In a terminal it shows the curses
# console; started by a service or with its output redirected it keeps the plain console (stdout / stdin).
#   ./server.sh [map] [port] [more + commands]      defaults: zombie_theater 3074
#   ./server.sh zombie_cosmodrome 3074 +set g_password secret
# Settings: server/main/server.cfg; log: server/main/console_mp.log.
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
. "$HERE/bo1_program.sh"
bo1_program 1048576
MAP="${1:-zombie_theater}"
PORT="${2:-3074}"
if [ $# -ge 2 ]; then shift 2; else shift $#; fi
mkdir -p "$HERE/server/main"
cd "$HERE"
exec "$PROGRAM" +set fs_b "$HERE" +set fs_h "$HERE/server" +set bo1_server 1 +set net_ip 0.0.0.0 +set net_port "$PORT" "$@" +devmap "$MAP"
EOF
    for f in "${OPENBSD_FLAVORS[@]}"; do chmod +x "$d/BO1Zombies-$f"; done
    chmod +x "$d/play.sh" "$d/server.sh" "$d/zmadmin" "$d/zmclient"
    cat > "$d/README.txt" << 'EOF'
BO1 Zombies, OpenBSD/amd64 port: client (OpenGL 4.3) and dedicated server
=========================================================================

PROGRAMS    BO1Zombies-8.0 for OpenBSD 8.0, BO1Zombies-current for -current (a snapshot): -current changes
            ABI between two releases. play.sh, server.sh, zmclient and zmadmin take the one for the running
            system; BO1_OPENBSD=8.0 or BO1_OPENBSD=current forces one. After a -current upgrade, take
            the package of a newer version if the program no longer starts.
CLIENT      ./zmclient                    launcher: solo game (map, mods, horde, nightmare), join a server
            (favourites and local network), or start the local server and join it; config.cfg, free dvars.
            Its Setup view copies the files of a game install but does not convert the zones: ffconv
            does not exist for OpenBSD (see the end of this file).
PLAY        ./play.sh                     opens the game's menu (Zombies, Solo, a map).
            FULLSCREEN=1 ./play.sh        full screen.
VULKAN      optional, OpenGL stays the default renderer: zmclient, Launch view, "Graphics API" Vulkan,
            then "Upscaling" (FSR 1.0, Arm ASR, supersampling); or BO1_GFX_BACKEND=vulkan ./play.sh.
            It needs shaders.spv beside the program, the Vulkan loader (doas pkg_add vulkan-loader) and a Mesa
            driver that gives Vulkan 1.3 (radv, anv). The game finds xenocara's drivers in
            /usr/X11R6/share/vulkan/icd.d by itself (VK_DRIVER_FILES, if set, chooses instead). Without a driver
            the game stops with "Couldn't initialize renderer": go back to OpenGL. Runs on an Intel UHD 630 (anv,
            -current); on other GPUs, send back main/console_mp.log (vk: and d3d9emu: lines).
JOIN        ./play.sh net 192.168.1.20:3074 MyName
            joins a dedicated server as soon as the menu is up, and goes back to it by itself after a drop.
SERVER      ./server.sh [map] [port]      defaults: zombie_theater 3074
            In a terminal it shows its curses console. Settings in server/main/server.cfg, log in
            server/main/console_mp.log.
TAB         while Tab is held, the zombies alive and those left in the round show on the left
            (zinfo mod, on by default in solo and on the server; "zinfo 0" in the console hides it).
ZOMBIES     /zm_where in the console: the position of each living zombie and its distance, nearest to
            farthest; also in console_mp.log.
SPEEDRUN    at the bottom of the loading screen: the settings that change the game and a SHA-512 hash of the
            program and the loaded zones (console_mp.log, runinfo: lines); "bo1_runinfo 2" keeps it in
            a corner in game. It tells apart two runs made with different files; it proves nothing.
ADMIN       ./zmadmin                     the server's admin console (players, game, settings, log).
            From this folder it also starts servers, several at once: one profile each (map, mods,
            port, rcon password, kept settings; F1, n to create one).
            ./zmadmin --start <profile> starts it as saved, without questions (--detach: no interface).
            ./zmadmin 192.168.1.20 -p <rcon_password> drives a remote server. ?: help in every view.

Requires: OpenBSD/amd64 with X, SDL2 (doas pkg_add sdl2), Python 3 for zmclient and zmadmin
(doas pkg_add python%3) and a graphics card whose Mesa driver gives OpenGL 4.3 (recent amdgpu, inteldrm).
OpenBSD counts the program's memory against the login class's datasize limit (/etc/login.conf): the
server takes about 650 MB of it on Kino, the client much more (textures, OpenGL driver). play.sh and server.sh
raise it to the class's maximum and warn under 3 GB (client) or 1 GB (server): a larger class is then
needed (staff, or a class of your own; usermod -L <class> <you>). zmclient and zmadmin raise it the same way for
the game and the servers they start.
Played on a real OpenBSD machine with OpenGL; Vulkan not yet: send back main/console_mp.log if something goes wrong.

EOF
    cat > "$d/LISEZMOI.txt" << 'EOF'
BO1 Zombies, portage OpenBSD/amd64 : client (OpenGL 4.3) et serveur dédié
=========================================================================

PROGRAMMES  BO1Zombies-8.0 pour OpenBSD 8.0, BO1Zombies-current pour -current (un snapshot) : -current change
            d'ABI entre deux versions. play.sh, server.sh, zmclient et zmadmin prennent celui du système qui
            tourne ; BO1_OPENBSD=8.0 ou BO1_OPENBSD=current en impose un. Après une mise à jour de -current, prenez
            le paquet d'une version plus récente si le programme ne démarre plus.
CLIENT      ./zmclient                    lanceur : partie solo (map, mods, horde, nightmare), rejoindre un serveur
            (favoris et réseau local), ou lancer le serveur local et le rejoindre ; config.cfg, dvars libres.
            Sa vue Installation copie les fichiers d'une install du jeu mais ne convertit pas les zones : ffconv
            n'existe pas pour OpenBSD (voir la fin de ce fichier).
JOUER       ./play.sh                     ouvre le menu du jeu (Zombies, Solo, une map).
            FULLSCREEN=1 ./play.sh        en plein écran.
VULKAN      facultatif, OpenGL reste le rendu par défaut : zmclient, vue Lancement, « API graphique » Vulkan,
            puis « Agrandissement » (FSR 1.0, Arm ASR, suréchantillonnage) ; ou BO1_GFX_BACKEND=vulkan ./play.sh.
            Il faut shaders.spv à côté du programme, le chargeur Vulkan (doas pkg_add vulkan-loader) et un pilote
            Mesa qui donne Vulkan 1.3 (radv, anv). Le jeu trouve seul les pilotes de xenocara dans
            /usr/X11R6/share/vulkan/icd.d (VK_DRIVER_FILES, s'il est défini, choisit à sa place). Sans pilote le
            jeu s'arrête sur « Couldn't initialize renderer » : repassez à OpenGL. Marche sur une Intel UHD 630
            (anv, -current) ; sur un autre GPU, renvoyez main/console_mp.log (lignes vk: et d3d9emu:).
REJOINDRE   ./play.sh net 192.168.1.20:3074 MonNom
            rejoint un serveur dédié dès que le menu est prêt, et y revient tout seul après une coupure.
SERVEUR     ./server.sh [map] [port]      par défaut : zombie_theater 3074
            Dans un terminal, il affiche sa console curses. Réglages dans server/main/server.cfg, journal dans
            server/main/console_mp.log.
TAB         en tenant Tab, les zombies en vie et ceux qui restent dans la manche s'affichent à gauche
            (mod zinfo, actif par défaut en solo et sur le serveur ; « zinfo 0 » dans la console le cache).
ZOMBIES     /zm_where dans la console : la position de chaque zombie vivant et sa distance, du plus proche au
            plus loin ; aussi dans console_mp.log.
SPEEDRUN    en bas de l'écran de chargement : les réglages qui changent la partie et un hash SHA-512 du
            programme et des zones chargées (console_mp.log, lignes runinfo:) ; « bo1_runinfo 2 » le garde dans
            un coin en jeu. Il distingue deux runs faites avec des fichiers différents ; il ne prouve rien.
ADMIN       ./zmadmin                     console d'administration du serveur (joueurs, partie, réglages, log).
            Depuis ce dossier, elle lance aussi des serveurs, plusieurs à la fois : un profil chacun (map, mods,
            port, mot de passe rcon, réglages gardés ; F1, n pour en créer un).
            ./zmadmin --start <profil> le lance tel qu'enregistré, sans question (--detach : sans interface).
            ./zmadmin 192.168.1.20 -p <rcon_password> pilote un serveur distant. ? : aide dans chaque vue.

Prérequis : OpenBSD/amd64 avec X, SDL2 (doas pkg_add sdl2), Python 3 pour zmclient et zmadmin
(doas pkg_add python%3) et une carte graphique dont le pilote Mesa donne OpenGL 4.3 (amdgpu, inteldrm récents).
OpenBSD compte la mémoire du programme dans la limite datasize de la classe de connexion (/etc/login.conf) : le
serveur en prend environ 650 Mo sur Kino, le client bien plus (textures, pilote OpenGL). play.sh et server.sh la
montent au maximum de la classe et préviennent sous 3 Go (client) ou 1 Go (serveur) : il faut alors une classe plus
large (staff, ou une classe à vous ; usermod -L <classe> <vous>). zmclient et zmadmin la montent de même pour le
jeu et les serveurs qu'ils lancent.
Joué sur une vraie machine OpenBSD avec OpenGL ; Vulkan pas encore : renvoyez main/console_mp.log en cas de problème.

EOF
    bo2_note en >> "$d/README.txt"
    bo2_note fr >> "$d/LISEZMOI.txt"
    if [ "$GAME_DATA" = 1 ]; then
        data_note en >> "$d/README.txt"
        data_note fr >> "$d/LISEZMOI.txt"
    else
        cat >> "$d/README.txt" << 'EOF'
This folder holds no game file. ffconv does not exist for OpenBSD: first install
the Windows or Linux package on a PC with your Call of Duty: Black Ops (Steam), run its installation there
(zmclient, Setup view, F7), then copy from that folder into this one: localization.txt, shaders.pack,
shaders.spv (for Vulkan), zone/ and main/ (its .iwd files and video/). They are then your own game files: keep
them for your own machines, do not publish them. Without shaders.spv, zmclient's Setup view compiles it
here with the system's glslang (doas pkg_add glslang), zone conversion unticked (z).
EOF
        cat >> "$d/LISEZMOI.txt" << 'EOF'
Ce dossier ne contient aucun fichier du jeu. ffconv n'existe pas pour OpenBSD : installez d'abord
le paquet Windows ou Linux sur un PC avec votre Call of Duty: Black Ops (Steam), faites-y l'installation (zmclient,
vue Installation, F7), puis copiez de ce dossier vers celui-ci : localization.txt, shaders.pack, shaders.spv
(pour Vulkan), zone/ et main/ (ses .iwd et video/). Ce sont alors vos propres fichiers de jeu : gardez-les pour vos
machines, ne les publiez pas. Sans shaders.spv, la vue Installation de zmclient le compile ici avec le glslang du
système (doas pkg_add glslang), conversion des zones décochée (z).
EOF
    fi
    write_version "$d" openbsd "programs: ${OPENBSD_FLAVORS[*]/#/BO1Zombies-}"
}

make_archive() { # <package dir name> <default kind>
    local kind="$ARCHIVE" name="$1"
    [ "$kind" = auto ] && kind="$2"
    case "$kind" in
    none) return 0 ;;
    zip)
        step "archive: $name.zip"
        rm -f "$OUT/$name.zip"
        (cd "$OUT" && zip -r -q -1 "$name.zip" "$name")
        ls -l "$OUT/$name.zip" | awk '{print $5, $9}'
        ;;
    tar)
        step "archive: $name.tar.gz"
        tar -czf "$OUT/$name.tar.gz" -C "$OUT" "$name"
        ls -l "$OUT/$name.tar.gz" | awk '{print $5, $9}'
        ;;
    esac
}

check_space "$OUT"
wants windows && { package_windows; make_archive "BO1Zombies_windows$SUFFIX" zip; }
wants linux && { package_linux; make_archive "BO1Zombies_linux$SUFFIX" tar; }
wants switch && { package_switch; make_archive "BO1Zombies_switch$SUFFIX" zip; }
wants openbsd && { package_openbsd; make_archive "BO1Zombies_openbsd$SUFFIX" tar; }

step "done: $OUT"
for p in "${PLATFORMS[@]}"; do du -sh "$OUT/BO1Zombies_$p$SUFFIX" | sed 's/\t/  /'; done
if [ "$GAME_DATA" = 1 ]; then
    echo "These packages hold your own game files: keep them for your own devices, never publish them."
else
    echo "These packages hold no game file: the player installs them from their own Black Ops (zmclient; Switch: Setup-Switch.bat, setup_switch.sh; OpenBSD: the files of a Windows or Linux install)."
fi
