#!/bin/sh
# Smoke-test a staged Linux portable BYOA package in a disposable data directory.
# Usage: scripts/test-portable.sh <install-dir> <disc.cue|.chd|.bin|.iso> [work-dir] [game.png] [launcher.png]
set -eu

if [ "$#" -lt 2 ] || [ "$#" -gt 5 ]; then
    echo "Usage: $0 install-dir disc [work-dir] [game.png] [launcher.png]" >&2
    exit 2
fi
here=$(cd -- "$(dirname -- "$0")" && pwd)
repo=$(cd -- "$here/.." && pwd)
install=$(cd -- "$1" && pwd)
disc=$(cd -- "$(dirname -- "$2")" && pwd)/$(basename -- "$2")
if [ "$#" -ge 3 ]; then
    mkdir -p -- "$3"
    work=$(cd -- "$3" && pwd)
else
    work=$(mktemp -d "${TMPDIR:-/tmp}/wach-portable-test.XXXXXX")
    trap 'rm -rf -- "$work"' EXIT HUP INT TERM
fi
screenshot_png=${4:-}
launcher_png=${5:-}
data="$work/data"
exe="$install/WachRecomp"
[ -x "$exe" ] || { echo "Missing executable: $exe" >&2; exit 1; }
[ -f "$disc" ] || { echo "Missing disc: $disc" >&2; exit 1; }
if [ -e "$data/complete" ]; then
    echo "Use a disposable data directory without prepared data: $data" >&2
    exit 1
fi

check_package() {
    if find "$install" \( -name '*.iso' -o -name '*.chd' -o -name '*.cue' -o -name '*.bin' \
        -o -name '*.img' -o -name '*.adx' -o -name '*.wav' -o -name 'complete' -o -name 'disc.json' -o -name 'track1.iso' \
        -o -name 'blocks_gen_*.cpp' -o -name 'libwachblocks.so' -o -name '*.ppm' \) -print | grep -q .; then
        echo "Portable package contains game-derived or generated files" >&2
        exit 1
    fi
    for dir in generated extracted recompdata complete logs saves music; do
        if [ -e "$install/$dir" ]; then
            echo "Portable package contains generated or user data: $dir" >&2
            exit 1
        fi
    done
}
check_package

mkdir -p -- "$data"
echo "== Rejecting a wrong input =="
if "$exe" --prepare --disc "$install/README.md" --data "$data" >"$work/wrong.log" 2>&1; then
    echo "Wrong input was accepted" >&2
    exit 1
fi
grep -q '^wrong-input game ' "$work/wrong.log" || {
    echo "Missing wrong-input diagnostic" >&2
    cat "$work/wrong.log" >&2
    exit 1
}
[ ! -e "$data/complete" ] || { echo "Marker written for wrong input" >&2; exit 1; }

echo "== First setup (validate, cook Track 1, extract 0;1, lift and compile blocks) =="
"$exe" --prepare --disc "$disc" --data "$data" >"$work/setup.log" 2>&1 || {
    cat "$work/setup.log" >&2
    exit 1
}
cat "$work/setup.log"
grep -q '^progress 1 Ready' "$work/setup.log"
for file in "$data/complete" "$data/disc.json" "$data/track1.iso" "$data/extracted/0" \
            "$data/generated/blocks_gen_000.cpp" "$data/libwachblocks.so" \
            "$data/work/fallback.jsonl" "$data/work/baseline_trace.jsonl"; do
    [ -s "$file" ] || { echo "Missing setup output: $file" >&2; exit 1; }
done
marker="$data/complete"
before=$(stat -c %Y "$marker")

echo "== Cached setup =="
"$exe" --prepare --disc "$disc" --data "$data" | tee "$work/cache.log"
grep -q '^progress 1 Ready' "$work/cache.log"
[ "$(stat -c %Y "$marker")" = "$before" ] || { echo "Cache was replaced" >&2; exit 1; }

echo "== Playing headless with the locally compiled module =="
(
    cd -- "$work"
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
        "$exe" --play --data "$data" --headless --frames 380 \
        --trace-out "$work/aot_trace.jsonl" --screenshot "$work/aot_play.ppm" \
        >"$work/play.log" 2>&1
) || {
    cat "$work/play.log" >&2
    exit 1
}
cat "$work/play.log"
grep -q 'engine      : static recompiler (AOT blocks) + interpreter fallback' "$work/play.log"
grep -Eq 'blocks      : [1-9][0-9]* registered, [0-9]+ executed, [0-9]+ fallback hits, [1-9][0-9]* AOT hits' "$work/play.log"
[ -s "$work/aot_play.ppm" ] || { echo "Missing screenshot PPM" >&2; exit 1; }

echo "== Launcher artwork extracted from the disc"
for art in launcher/art/title.ppm launcher/art/prologue.ppm launcher/art/scene.ppm; do
    [ -s "$data/$art" ] || { echo "Missing launcher artwork: $data/$art" >&2; exit 1; }
done
grep -q '"launcher_art"' "$data/disc.json" || { echo "disc.json lacks launcher_art" >&2; exit 1; }

echo "== Music library extracted from the disc"
for file in "$data/music/manifest.json" "$data/music/complete" \
            "$data/music/tracks/bgm_000.adx" "$data/music/tracks/bgm_091.adx" \
            "$data/music/tracks/cdda_03.wav" "$data/music/tracks/cdda_04.wav" "$data/music/tracks/cdda_05.wav"; do
    [ -s "$file" ] || { echo "Missing music output: $file" >&2; exit 1; }
done
grep -q '"complete": true' "$data/music/manifest.json" || { echo "music manifest is not complete" >&2; exit 1; }
grep -q '"tracks_total": 95' "$data/music/manifest.json" || { echo "music manifest track count mismatch" >&2; exit 1; }
grep -q '"music_complete": true' "$data/disc.json" || { echo "disc.json lacks music_complete" >&2; exit 1; }
[ "$(find "$data/music/tracks" -type f | wc -l)" -eq 95 ] || { echo "Expected 95 music track files" >&2; exit 1; }

echo "== Cached music extraction (keeps valid files)"
music_marker_before=$(stat -c %Y "$data/music/complete")
"$exe" --extract-music --data "$data" >"$work/music_cache.log" 2>&1 || {
    cat "$work/music_cache.log" >&2
    exit 1
}
grep -q '^progress 1 Music ready' "$work/music_cache.log"
grep -q '"tracks_valid": 95' "$data/music/manifest.json" || { echo "Cached music recheck lost tracks" >&2; exit 1; }

echo "== Launcher screenshots (headless, every page)"
launcher_ok=1
for page in home prepare settings controls language saves music about; do
    if SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "$exe" --launcher-screenshot "$work/launcher-$page.png" \
        --data "$data" --launcher-page "$page" --headless >"$work/launcher-$page.log" 2>&1; then
        [ -s "$work/launcher-$page.png" ] || { echo "Missing launcher screenshot PNG for $page" >&2; exit 1; }
    else
        if grep -q "requires SDL3" "$work/launcher-$page.log"; then
            echo "launcher UI not built in this package (SDL3 absent); skipping launcher screenshots"
            launcher_ok=0
            break
        fi
        cat "$work/launcher-$page.log" >&2
        exit 1
    fi
done
if [ "$launcher_ok" = 1 ]; then
    if [ -n "$launcher_png" ]; then
        mkdir -p -- "$(dirname -- "$launcher_png")"
        cp -- "$work/launcher-home.png" "$launcher_png"
        echo "launcher screenshot: $launcher_png"
    fi
    echo "== Launcher keyboard/gamepad navigation smoke"
    nav_data="$work/launcher-nav-data"
    mkdir -p -- "$nav_data"
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "$exe" --launcher-screenshot "$work/nav-home.png" \
        --data "$nav_data" --launcher-page home --headless >"$work/nav-home.log" 2>&1 || {
        cat "$work/nav-home.log" >&2
        exit 1
    }
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "$exe" --launcher-screenshot "$work/nav-settings.png" \
        --data "$nav_data" --launcher-page home --headless --launcher-press down,return >"$work/nav-kb.log" 2>&1 || {
        cat "$work/nav-kb.log" >&2
        exit 1
    }
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "$exe" --launcher-screenshot "$work/nav-settings-pad.png" \
        --data "$nav_data" --launcher-page home --headless --launcher-press pad:down,pad:a >"$work/nav-pad.log" 2>&1 || {
        cat "$work/nav-pad.log" >&2
        exit 1
    }
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "$exe" --launcher-screenshot "$work/nav-prepare.png" \
        --data "$nav_data" --launcher-page home --headless --launcher-press return >"$work/nav-prepare.log" 2>&1 || {
        cat "$work/nav-prepare.log" >&2
        exit 1
    }
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "$exe" --launcher-screenshot "$work/nav-back-return.png" \
        --data "$nav_data" --launcher-page home --headless --launcher-press down,return,escape,return >"$work/nav-esc.log" 2>&1 || {
        cat "$work/nav-esc.log" >&2
        exit 1
    }
    cmp -s "$work/nav-settings.png" "$work/nav-home.png" && {
        echo "keyboard navigation did not leave the home page" >&2
        exit 1
    }
    cmp -s "$work/nav-settings-pad.png" "$work/nav-home.png" && {
        echo "gamepad navigation did not leave the home page" >&2
        exit 1
    }
    cmp -s "$work/nav-settings.png" "$work/nav-settings-pad.png" || {
        echo "keyboard and gamepad navigation opened different pages" >&2
        exit 1
    }
    cmp -s "$work/nav-back-return.png" "$work/nav-prepare.png" || {
        echo "escape did not return to the home page with the primary action focused" >&2
        exit 1
    }
    echo "launcher navigation: PASS"
fi

echo "== Comparing AOT trace against the interpreter baseline"
if [ -f "$repo/tools/recomp/verify_trace.py" ]; then
    python3 "$repo/tools/recomp/verify_trace.py" --runtime "$work/aot_trace.jsonl" \
        --oracle "$data/work/baseline_trace.jsonl" --json "$work/verify.json"
    grep -q '"ok": true' "$work/verify.json" || { echo "AOT trace mismatch" >&2; exit 1; }
else
    echo "verify_trace.py not found; skipping trace comparison"
fi

if [ -n "$screenshot_png" ] && command -v ffmpeg >/dev/null 2>&1; then
    mkdir -p -- "$(dirname -- "$screenshot_png")"
    ffmpeg -y -v error -i "$work/aot_play.ppm" -frames:v 1 "$screenshot_png"
    echo "screenshot: $screenshot_png"
fi

if [ -e "$data/profile" ]; then
    echo "Unexpected player profile created" >&2
    exit 1
fi
check_package
echo "PASS Linux portable setup and checks"
