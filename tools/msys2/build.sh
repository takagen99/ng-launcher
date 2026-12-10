#!/bin/bash
# Build kof-studio (and the launcher) with MSYS2 UCRT64; copy into the package folder. Arg 1: source dir.
set -eu
SRC="$1"; B="$SRC/build/native"
cmake -S "$SRC" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release > "$B.config.log" 2>&1 || { tail -30 "$B.config.log"; exit 1; }
if ! cmake --build "$B" --target kof-studio neogeo-launcher > "$B.build.log" 2>&1; then
  grep -E 'error|undefined reference|warning' "$B.build.log" | head -40; exit 1; fi
grep -E 'warning' "$B.build.log" | grep studio | head -20 || true
mkdir -p "$SRC/dist/NeoGeoLauncher/assets" && cp -r "$SRC/assets/kof98" "$SRC/dist/NeoGeoLauncher/assets/" &&
  { [ ! -d "$SRC/assets/kof94" ] || cp -r "$SRC/assets/kof94" "$SRC/dist/NeoGeoLauncher/assets/"; } && cp "$B/kof-studio.exe" "$B/neogeo-launcher.exe" "$SRC/dist/NeoGeoLauncher/"
echo built
